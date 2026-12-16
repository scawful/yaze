#include "zelda3/playtest/gameplay_recording.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "util/indexed_png.h"
#include "util/macro.h"

namespace yaze::zelda3::playtest::internal {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using absl::StrFormat;

constexpr size_t kMiB = 1024 * 1024;
constexpr int kMaxFrames = 10000000;

absl::StatusOr<std::string> ReadText(const fs::path& path, size_t limit) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    return absl::NotFoundError("Missing file: " + path.string());
  }
  auto size = fs::file_size(path, ec);
  if (ec || size > limit) {
    return absl::InvalidArgumentError("Cannot read bounded file: " +
                                      path.string());
  }
  std::ifstream in(path, std::ios::binary);
  std::string text(size, '\0');
  if (!in.read(text.data(), size) || in.peek() != EOF) {
    return absl::DataLossError("Incomplete or changing file: " + path.string());
  }
  return text;
}

absl::StatusOr<std::string> CheckInputLog(const fs::path& root,
                                          const std::string& sha) {
  std::error_code ec;
  fs::path path;
  for (fs::directory_iterator it(root, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it->path().extension() != ".jsonl" ||
        it->path().stem().extension() != ".inputs")
      continue;
    if (!path.empty())
      return absl::InvalidArgumentError("Multiple native input logs");
    path = it->path();
  }
  if (ec || path.empty())
    return absl::NotFoundError("Missing native input log");
  ASSIGN_OR_RETURN(auto data, ReadText(path, kMiB));
  std::istringstream lines(data);
  std::string line, runtime;
  bool closed = false;
  while (std::getline(lines, line)) {
    if (line.empty())
      continue;
    const Json event = Json::parse(line, nullptr, false);
    if (!event.is_object())
      return absl::InvalidArgumentError("Malformed native input event");
    if (runtime.empty() && event.contains("event") && event["event"] == "rom" &&
        event.contains("frame") && InRange(event["frame"], 0, 0) &&
        event.contains("runtime") && event["runtime"].is_string() &&
        event.contains("sha256") && event["sha256"] == sha) {
      runtime = event["runtime"].get<std::string>();
      if (runtime.empty())
        return absl::InvalidArgumentError("Missing native runtime identity");
    } else if (!runtime.empty() && !closed && event.contains("event") &&
               event["event"] == "command_exit" && event.contains("code") &&
               InRange(event["code"], 0, 0)) {
      closed = true;
    } else {
      return absl::FailedPreconditionError(
          "Expected one matching ROM at frame zero and a clean exit. Check ROM "
          "hash, writes and session ancestry.");
    }
  }
  if (!closed)
    return absl::FailedPreconditionError("Native run has no clean exit");
  ASSIGN_OR_RETURN(auto audit, ReadText(root / "audit.txt", 4096));
  if (absl::StripAsciiWhitespace(audit) != runtime + " loaded ROM " + sha)
    return absl::FailedPreconditionError(
        "Input audit does not match the session and cartridge");
  return runtime;
}

absl::StatusOr<unsigned> Buttons(const std::string& text) {
  constexpr std::array<std::string_view, 12> names = {
      "A",    "B",     "X", "Y", "UP",    "DOWN",
      "LEFT", "RIGHT", "L", "R", "START", "SELECT"};
  unsigned result = 0;
  if (text.empty())
    return result;
  for (std::string_view token : absl::StrSplit(text, '+')) {
    const auto it = std::find(names.begin(), names.end(), token);
    if (it == names.end())
      return absl::InvalidArgumentError("Unknown controller button");
    const unsigned bit = 1u << (it - names.begin());
    if (result & bit)
      return absl::InvalidArgumentError("Repeated controller button");
    result |= bit;
  }
  return result;
}

absl::StatusOr<std::vector<ControllerSpan>> ReadTape(const fs::path& path) {
  ASSIGN_OR_RETURN(auto tape, ReadDocument(path, 16 * kMiB));
  if (!tape.is_object() || !tape.contains("schema") ||
      tape["schema"] != "oos.controller-tape.v1" || !tape.contains("entries") ||
      !tape["entries"].is_array() || tape["entries"].empty())
    return absl::InvalidArgumentError(
        "Expected a nonempty oos.controller-tape.v1");
  int frame = 0;
  std::vector<ControllerSpan> inputs;
  for (const auto& row : tape["entries"]) {
    if (!row.is_array() || row.size() != 2 || !row[0].is_string() ||
        !InRange(row[1], 1, kMaxFrames - frame))
      return absl::InvalidArgumentError(
          "Invalid controller span or excessive tape length");
    ASSIGN_OR_RETURN(auto mask, Buttons(row[0].get<std::string>()));
    frame += row[1].get<int>();
    inputs.push_back({frame, mask});
  }
  return inputs;
}

// Legacy observers print bounded arrays of numeric tuples with quoted hex
// sprite IDs. Normalize the delimiters only. Never evaluate a trace as code.
absl::StatusOr<Json> Tuples(std::string text) {
  if (text.size() > 8192)
    return absl::InvalidArgumentError("Actor row too large");
  for (char& c : text) {
    if (c == '(')
      c = '[';
    if (c == ')')
      c = ']';
    if (c == '\'')
      c = '"';
  }
  auto rows = Json::parse(text, nullptr, false);
  if (!rows.is_array() || rows.size() > 16)
    return absl::InvalidArgumentError("Invalid actor array");
  unsigned slots = 0;
  for (auto& row : rows) {
    if (!row.is_array() || row.size() < 4 || !InRange(row[0], 0, 15))
      return absl::InvalidArgumentError("Invalid actor slot");
    const unsigned bit = 1u << row[0].get<int>();
    if (slots & bit)
      return absl::InvalidArgumentError("Duplicate actor slot");
    slots |= bit;
    if (row[1].is_string()) {
      int id;
      if (!absl::SimpleHexAtoi(row[1].get<std::string>(), &id))
        return absl::InvalidArgumentError("Invalid actor ID");
      row[1] = id;
    }
    if (!InRange(row[1], 0, 255))
      return absl::InvalidArgumentError("Actor ID outside byte range");
  }
  return rows;
}

absl::Status ReadActorLine(const std::string& line, bool states,
                           std::map<int, Observation>& frames) {
  std::istringstream in(line);
  int frame;
  std::string keyword;
  const auto pos = line.find(states ? " [" : " actors [");
  if (!(in >> keyword >> frame) || !frames.count(frame) ||
      pos == std::string::npos)
    return absl::InvalidArgumentError("Unbound actor trace");
  Observation& snapshot = frames.at(frame);
  if (states ? (!snapshot.has_actors || snapshot.has_states)
             : snapshot.has_actors)
    return absl::InvalidArgumentError("Duplicate or unordered actor trace");
  ASSIGN_OR_RETURN(auto rows, Tuples(line.substr(line.find('[', pos))));
  for (const auto& row : rows) {
    const int slot = row[0], id = row[1];
    if (states) {
      auto it = snapshot.actors.find(slot);
      if (it == snapshot.actors.end() || it->second.id != id ||
          !InRange(row[2], 0, 255) || !InRange(row[3], 0, 255))
        return absl::InvalidArgumentError(
            "Animation states do not match actors");
      it->second.state = row[2];
      it->second.subtype = row[3];
    } else {
      if (!InRange(row[2], -65535, 65535) || !InRange(row[3], -65535, 65535))
        return absl::InvalidArgumentError("Invalid actor coordinates");
      snapshot.actors.emplace(slot, Actor{id, row[2], row[3]});
    }
  }
  if (states) {
    if (rows.size() != snapshot.actors.size())
      return absl::InvalidArgumentError("Partial animation state trace");
    snapshot.has_states = true;
  } else {
    snapshot.has_actors = true;
  }
  return absl::OkStatus();
}

absl::Status ReadObservations(Recording& run) {
  std::error_code ec;
  fs::path path = run.root / "output.log";
  if (!fs::exists(path, ec))
    path = run.root.string() + ".log";
  ASSIGN_OR_RETURN(auto data, ReadText(path, 64 * kMiB));
  std::istringstream lines(std::move(data));
  std::string line;
  bool blank = false;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    // A palette snapshot can leave one debugger prompt on the following
    // numbered observation. Never strip a prompt from a start or audit line.
    constexpr std::string_view kPrompt = "(Pdb) ";
    if (line.starts_with(kPrompt) && line.size() > kPrompt.size() &&
        absl::ascii_isdigit(line[kPrompt.size()]) &&
        line.find(" m ", kPrompt.size()) != std::string::npos) {
      line.erase(0, kPrompt.size());
    }
    if (line.starts_with("blank SRAM ")) {
      if (blank || line != "blank SRAM 8192" || !run.frames.empty())
        return absl::InvalidArgumentError("Expected a single blank-SRAM run");
      blank = true;
    } else if (line.starts_with("detail ") || line.starts_with("states ")) {
      RETURN_IF_ERROR(
          ReadActorLine(line, line.starts_with("states "), run.frames));
    } else if (!line.empty() && absl::ascii_isdigit(line[0]) &&
               line.find(" m ") != std::string::npos) {
      std::istringstream row(line);
      Observation o{};
      int frame;
      std::string m, room, area, cam, hp;
      if (!blank ||
          !(row >> frame >> m >> o.module >> o.submodule >> room >> area >>
            o.x >> o.y >> cam >> o.camera_x >> o.camera_y >> hp >> o.hp) ||
          !absl::SimpleHexAtoi(room, &o.room) ||
          !absl::SimpleHexAtoi(area, &o.area) || m != "m" || cam != "cam" ||
          hp != "hp" || frame < 1 || o.hp < 0 || o.hp > 255 || o.module < 0 ||
          o.module > 255 || o.submodule < 0 || o.submodule > 255 ||
          o.room < 0 || o.room > 65535 || o.area < 0 || o.area > 255 ||
          frame > run.inputs.back().end || run.frames.count(frame))
        return absl::InvalidArgumentError(
            "Invalid or repeated frame, missing blank SRAM or short tape");
      std::string tick, face;
      if ((row >> tick) && tick == "tick") {
        if (!(row >> o.tick >> face >> o.facing) || face != "face" ||
            o.tick < 0 || o.tick > 255 || o.facing < 0 || o.facing > 255)
          return absl::InvalidArgumentError("Invalid game counter or facing");
        std::string location;
        if ((row >> location) && location == "indoors" &&
            (!(row >> o.indoors) || o.indoors < 0 || o.indoors > 1))
          return absl::InvalidArgumentError("Invalid indoor flag");
      }
      run.frames.emplace(frame, o);
    }
  }
  if (!blank || run.frames.empty())
    return absl::FailedPreconditionError(
        "Missing blank SRAM marker or frame trace");
  return absl::OkStatus();
}

}  // namespace

bool InRange(const Json& value, int low, int high) {
  if (value.is_number_unsigned()) {
    const auto n = value.get<uint64_t>();
    return high >= 0 && n <= static_cast<uint64_t>(high) &&
           (low <= 0 || n >= static_cast<uint64_t>(low));
  }
  if (!value.is_number_integer())
    return false;
  const auto n = value.get<int64_t>();
  return n >= low && n <= high;
}

bool Actor::operator==(const Actor& other) const = default;

absl::StatusOr<Json> ReadDocument(const fs::path& path, size_t max_bytes) {
  ASSIGN_OR_RETURN(auto text, ReadText(path, max_bytes));
  auto json = Json::parse(text, nullptr, false);
  if (json.is_discarded())
    return absl::InvalidArgumentError("Malformed JSON: " + path.string());
  return json;
}

absl::StatusOr<Recording> Recording::Open(const fs::path& directory,
                                          const std::string& sha) {
  if (sha.size() != 64 || !std::all_of(sha.begin(), sha.end(), [](char c) {
        return absl::ascii_isxdigit(c);
      }))
    return absl::InvalidArgumentError("Expected a pinned 64-digit SHA-256");
  Recording run;
  run.root = directory.lexically_normal();
  run.sha256 = absl::AsciiStrToLower(sha);
  ASSIGN_OR_RETURN(run.runtime, CheckInputLog(run.root, run.sha256));
  ASSIGN_OR_RETURN(run.inputs, ReadTape(run.root / "played.json"));
  RETURN_IF_ERROR(ReadObservations(run));
  return run;
}

int FirstInputDifference(const Recording& a, const Recording& b, int through) {
  size_t i = 0, j = 0;
  int end = 0;
  while (end < through) {
    if (i == a.inputs.size() || j == b.inputs.size() ||
        a.inputs[i].buttons != b.inputs[j].buttons)
      return end + 1;
    end = std::min(a.inputs[i].end, b.inputs[j].end);
    if (a.inputs[i].end == end)
      ++i;
    if (b.inputs[j].end == end)
      ++j;
  }
  return -1;
}

absl::StatusOr<std::map<int, SlotSample>> Recording::ReadSlot(
    int slot, int from, int to, int on_return) const {
  ASSIGN_OR_RETURN(auto raw, ReadText(root / "pad.csv", 64 * kMiB));
  std::istringstream in(std::move(raw));
  std::string line;
  if (!std::getline(in, line) ||
      !line.starts_with(
          "frame room module submodule spriteRoom px py camX camY killedHex "
          "slots(slot,id,state,x,y,ai,off,defl,placement,subtype"))
    return absl::InvalidArgumentError(
        "Need the continuous room and slot trace in pad.csv");
  std::map<int, SlotSample> samples;
  while (std::getline(in, line)) {
    std::istringstream row(line);
    int frame;
    if (!(row >> frame))
      return absl::InvalidArgumentError("Invalid slot trace frame");
    if (frame < from || frame > std::max(to, on_return))
      continue;
    SlotSample s{};
    std::string room, killed, world;
    size_t start = line.find('['), stop = line.rfind(']');
    if (start == std::string::npos || stop == std::string::npos ||
        stop < start ||
        !(row >> room >> s.module >> s.submodule >> s.sprite_room >> s.x >>
          s.y >> s.camera_x >> s.camera_y >> killed) ||
        !(std::istringstream(line.substr(stop + 1)) >> s.indoors >> world) ||
        !absl::SimpleHexAtoi(room, &s.room) || killed.size() != 4 ||
        !absl::SimpleHexAtoi(killed, &s.killed) || s.killed < 0 ||
        s.killed > 65535 || s.indoors != 1 || s.camera_x < 0 ||
        s.camera_x > 65535 || s.camera_y < 0 || s.camera_y > 65535 ||
        !absl::SimpleHexAtoi(world, &s.world) || samples.count(frame))
      return absl::InvalidArgumentError(
          StrFormat("Invalid room sample at f%d", frame));
    // The native trace records the two UWDEATH bytes in memory order.
    s.killed = (s.killed >> 8) | ((s.killed & 255) << 8);
    ASSIGN_OR_RETURN(auto rows, Tuples(line.substr(start, stop - start + 1)));
    for (const auto& actor : rows) {
      if (actor[0] != slot)
        continue;
      if (actor.size() < 10 || !InRange(actor[2], 0, 255) ||
          !InRange(actor[3], -65535, 65535) ||
          !InRange(actor[4], -65535, 65535) || !InRange(actor[6], 0, 255) ||
          !InRange(actor[8], 0, 255) || !InRange(actor[9], 0, 255))
        return absl::InvalidArgumentError(
            StrFormat("Invalid slot %d at f%d", slot, frame));
      if (samples.count(frame))
        return absl::InvalidArgumentError(
            StrFormat("Repeated sprite slot %d at f%d", slot, frame));
      s.id = actor[1];
      s.state = actor[2];
      s.actor_x = actor[3];
      s.actor_y = actor[4];
      s.paused = actor[6];
      s.placement = actor[8];
      s.subtype = actor[9];
      samples.emplace(frame, s);
    }
  }
  return samples;
}

absl::StatusOr<Json> Recording::ReadOam(int frame) const {
  ASSIGN_OR_RETURN(
      auto rows,
      ReadDocument(root / (std::to_string(frame) + ".json"), 128 * 1024));
  if (!rows.is_array() || rows.size() > 128)
    return absl::InvalidArgumentError(
        StrFormat("Invalid OAM list at f%d", frame));
  std::array<bool, 128> used{};
  for (const auto& e : rows) {
    auto number = [&e](const char* key, int lo, int hi) {
      return e.contains(key) && InRange(e[key], lo, hi);
    };
    auto boolean = [&e](const char* key) {
      return e.contains(key) && e[key].is_boolean();
    };
    if (!number("index", 0, 127) || !number("x", -256, 511) ||
        !number("y", -255, 255) || !number("tile", 0, 255) ||
        !number("page", 0, 1) || !number("palette", 0, 7) ||
        !number("priority", 0, 3) || !boolean("hflip") || !boolean("vflip") ||
        !boolean("large") || !boolean("visible") || used[e["index"].get<int>()])
      return absl::InvalidArgumentError(
          StrFormat("Invalid or duplicate OAM entry at f%d", frame));
    used[e["index"].get<int>()] = true;
  }
  std::sort(rows.begin(), rows.end(), [](const Json& a, const Json& b) {
    return a["index"] < b["index"];
  });
  return rows;
}

std::string Recording::Image(int frame) const {
  return (root / (std::to_string(frame) + ".png")).string();
}

absl::StatusOr<std::vector<uint8_t>> Recording::ReadPixels(int frame) const {
  ASSIGN_OR_RETURN(auto raw, ReadText(Image(frame), 2 * kMiB));
  std::vector<uint8_t> bytes(raw.begin(), raw.end());
  int width, height;
  if (!util::ReadPngHeaderSize(bytes, width, height) || width != 256 ||
      height != 224)
    return absl::InvalidArgumentError(
        StrFormat("Expected a native 256x224 capture at f%d", frame));
  ASSIGN_OR_RETURN(auto png, util::DecodePng(bytes));
  if (!png.indexed)
    return std::move(png.rgba);
  std::vector<uint8_t> rgba;
  rgba.reserve(4 * png.indices.size());
  for (const auto index : png.indices) {
    if (index >= png.palette.size())
      return absl::InvalidArgumentError("Invalid PNG palette index");
    const auto& color = png.palette[index];
    rgba.insert(rgba.end(), color.begin(), color.end());
  }
  return rgba;
}

}  // namespace yaze::zelda3::playtest::internal
