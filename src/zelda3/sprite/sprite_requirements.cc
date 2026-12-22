#include "zelda3/sprite/sprite_requirements.h"

#include <algorithm>
#include <bitset>
#include <cctype>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "hacks/oracle/fortress_sprite_graphics.h"
#include "nlohmann/json.hpp"
#include "rom/snes.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::zelda3 {
namespace {

using nlohmann::json;

// Oracle's test_overworld_sprite_art.py walks these draw paths on the CPU.
// The low bit in the OAM property selects the page. An $EE on page 0
// references global $7A, regardless of the variable sheet in SP3.
bool HasFixedWhirlpoolDraw(const Rom& rom, int map, int phase, int row) {
  if (phase != 1 && phase != 2)
    return false;
  const bool measured =
      (map == 0x0A && (row == 7 || row == 4)) || (map == 0x0F && row == 3) ||
      ((map == 0x15 || map == 0x18 || map == 0x33 || map == 0x35) &&
       row == 4) ||
      (map == 0x35 && phase == 2 && (row == 0x0E || row == 0x39));
  if (!measured)
    return false;
  // Match check_sprite_sheet_compat._measured_outdoor_draws, including the
  // dispatch table and the branch that sends Castle to a different handler.
  constexpr std::pair<uint32_t, size_t> spans[] = {
      {0x1E8BB5, 2},  {0x0DB85C, 21}, {0x0DB413, 1},
      {0x1EEE56, 10}, {0x1EEEA5, 49}, {0x06DBF0, 8},
      {0x06DC10, 60}, {0x06DBBE, 1},  {0x06DAE3, 1},
  };
  std::string code;
  for (const auto& [address, length] : spans) {
    const auto pc = SnesToPc(address);
    if (pc + length > rom.size())
      return false;
    code.append(reinterpret_cast<const char*>(rom.data() + pc), length);
  }
  return core::ComputeSourceArtifactSha256(code) ==
         "db82ac275529b6bd89a77c7ccd7ad811207722575d9593dbf95f625f7151939a";
}

// Oracle's room-local loaders are linked independently on each build. Validate
// both cache paths, the exact dispatch and the draw before changing a binding.
// Unknown revisions retain the raw table, including editable cartridges.
// Keep in sync with check_sprite_sheet_compat._compiled_hazard_slots.
class RoomSheetReader {
 public:
  explicit RoomSheetReader(const Rom& rom) : rom_(rom) {}

  bool HasCannonSheet() const {
    // The extended slot-2 dispatcher keeps the Spark branch at $00C and
    // substitutes $2E for $25 only in $00B. Both entry paths must reach it.
    const auto sheet = Loader(0x00E1DE, 0x00D757, 0x49);
    return Matches(
        sheet,
        {0xc9, 0x25, 0xd0, 0x2e, 0x48, 0xa5, 0x1b, 0xc9, 0x01, 0xd0, 0x26,
         0xa5, 0xa1, 0xd0, 0x22, 0xa5, 0xa0, 0xc9, 0x0b, 0xd0, 0x0c, 0xad,
         0xa3, 0x0a, 0xc9, 0x75, 0xd0, 0x15, 0x68, 0xa9, 0x2e, 0x80, 0x11,
         0xc9, 0x0c, 0xd0, 0x0c, 0xad, 0xa3, 0x0a, 0xc9, 0x7a, 0xd0, 0x05,
         0x68, 0xa9, 0x1f, 0x80, 0x01, 0x68, 0x8f, 0xfe, 0xc2, 0x7e, 0x6b});
  }

  // The ship revision keeps the Spark branch and selects the rat/Keese
  // sheet only for the shared hold and cabin group. It has no $00B cannon.
  bool HasShipSheet() const {
    return Block(
        Loader(0x00E1DE, 0x00D757, 0x49), 0x4C,
        "be49ad31fcf257f944b16cfb2f71c0ff27b4135f9c8c7d1fc20a92c205d56c4d");
  }

  bool HasSparkDraw() const {
    const auto sheet = Loader(0x00E1DE, 0x00D757, 0x49);
    const auto draw = Target(0x05933F, 0x22);
    const bool original = Matches(
        sheet, {0xc9, 0x25, 0xd0, 0x1e, 0x48, 0xa5, 0x1b, 0xc9, 0x01, 0xd0,
                0x16, 0xa5, 0xa1, 0xd0, 0x12, 0xa5, 0xa0, 0xc9, 0x0c, 0xd0,
                0x0c, 0xad, 0xa3, 0x0a, 0xc9, 0x7a, 0xd0, 0x05, 0x68, 0xa9,
                0x1f, 0x80, 0x01, 0x68, 0x8f, 0xfe, 0xc2, 0x7e, 0x6b});
    return (original || HasCannonSheet() || HasShipSheet()) &&
           Matches(draw, {0xbd, 0x20, 0x0e, 0xc9, 0x5c, 0xd0, 0x31, 0xa5, 0x1b,
                          0xc9, 0x01, 0xd0, 0x2b, 0xa5, 0xa1, 0xd0, 0x27, 0xa5,
                          0xa0, 0xc9, 0x0c, 0xd0, 0x21, 0xad, 0xa3, 0x0a, 0xc9,
                          0x7a, 0xd0, 0x1a, 0xaf, 0xfe, 0xc2, 0x7e, 0xc9, 0x1f,
                          0xd0, 0x12, 0xbd, 0xc0, 0x0d, 0x48, 0xa9, 0x0f, 0x9d,
                          0xc0, 0x0d, 0x22, 0xf0, 0xdb, 0x06, 0x68, 0x9d, 0xc0,
                          0x0d, 0x6b, 0x5c, 0xf0, 0xdb, 0x06}) &&
           Matches(0x06DB60, {0x65}) && Matches(0x06DA7D, {0xa8});
  }

  bool HasSlot3Loader() const {
    auto sheet = Loader(0x00E1ED, 0x00D775, 0x37);
    // The Prison Blade Armos branch moves the common tail by 20 bytes.
    if (!sheet &&
        Block(
            Target(0x00E1ED, 0x22), 0x4B,
            "127648616a94214bdb9a8f9df319422ffe2f0db89e63b162542a378868a23da4"))
      sheet = Loader(0x00E1ED, 0x00D775, 0x4B);
    constexpr uint8_t dispatch[] = {
        0x48, 0xa5, 0x1b, 0xc9, 0x01, 0xd0, 0x34, 0xa5, 0xa1, 0xf0, 0x1a, 0xc9,
        0x01, 0xd0, 0x2c, 0xa5, 0xa0, 0xc9, 0x3d, 0xd0, 0x26, 0xad, 0xa3, 0x0a,
        0xc9, 0x77, 0xd0, 0x1f, 0x68, 0xc9, 0x38, 0xd0, 0x1b, 0xa9, 0x52, 0x80,
        0x17, 0xa5, 0xa0, 0xc9, 0x0c, 0xd0, 0x10, 0xad, 0xa3, 0x0a, 0xc9, 0x7a,
        0xd0, 0x09, 0x68, 0xc9, 0x52, 0xd0, 0x05, 0xa9, 0x1b, 0x80, 0x01, 0x68};
    if (!Matches(sheet, dispatch))
      return false;
    const auto tail = Target(sheet + sizeof(dispatch), 0x5c);
    return Matches(tail, {0xc9, 0x52, 0xd0, 0x1e}) &&
           Matches(tail + 0x22, {0x8f, 0xff, 0xc2, 0x7e, 0x28, 0x6b});
  }

  // These checks pair the full room load with its scrolling counterpart.
  // Follow actor pointers instead of recognizing a particular cartridge.
  bool HasCastleGraphics() const {
    // Room identity alone is insufficient. Follow the actor's actual
    // dispatcher, then check the three transfers, pose tables and art.
    const auto actor = rom_.ReadLong(SnesToPc(0x30806E + 3 * 0x1D));
    if (!actor.ok() || !KnightReader() ||
        !Matches(*actor + 0x18, {0xb0, 0x08, 0xc0, 0xff, 0xf0, 0x0d}))
      return false;
    const auto draw = LocalTarget(*actor + 0x15, 0x20);
    const auto layout = LocalTarget(draw + 0x5b, 0x4c);
    const auto body = Target(layout, 0x22);
    const auto base = Target(body, 0x22);
    if (base >> 16 != 0x79 || body != base + 0x2EC ||
        !Matches(layout + 4, {0x90, 0x02, 0x18, 0x60}) ||
        Target(0x00805D, 0x5c) != 0xECB800 ||
        Target(0x008B25, 0x5c) != 0xE98000)
      return false;
    uint32_t ready = 0x6CB800;
    if (Matches(ready, {0xaf, 0x80, 0xf7, 0x7f, 0x0f, 0x9a, 0xf7, 0x7f, 0xf0,
                        0x04, 0x22}) &&
        Matches(ready + 14, {0x22}))
      ready += 18;
    if (!Matches(ready, {0xaf, 0xd5, 0x5a, 0x7f, 0xc9, 0xfc, 0xd0, 0x04}) ||
        Target(ready + 8, 0x22) != ((base + 0x470) | 0x800000) ||
        Target(0x008BAA, 0x22) != ((base + 0x6EE) | 0x800000))
      return false;
    // The first upload gate and the two animal callbacks changed across
    // releases. The table covers complete dispatch prefixes, not offsets
    // found by searching for a JSL anywhere in the bank.
    constexpr fortress::Payload prefixes[] = {
        {0x698000, 0x144,
         "d0f3d1223f1d18d5073a047f03b19c4adcd5af157d15c97a9addc4c30fc2dfe2"},
        {0x698000, 0x144,
         "c0b98927f65106b37186210cd412ee62bc6f7a2ef7013f437a919c2901f3a7e9"},
        {0x698000, 0x13E,
         "1b76fbe1a58703acd26e216b4d179666ef129c1245fca95e3b687bccea21a590"},
        {0x698000, 0xBA,
         "bc7fcde4441dd549d18783fac1fcc9ba36f72a8aba4a7aa629c41199f26fb445"},
        {0x698000, 0xBA,
         "1ee389d54f9e87a9872d97ad807b3057d31a145653e04718d62df872a970f6ab"}};
    if (!std::ranges::any_of(prefixes, [&](const auto& prefix) {
          return Target(prefix.address + prefix.size, 0x22) ==
                     ((base + 0x89) | 0x800000) &&
                 fortress::MatchesBlock(rom_, prefix);
        }))
      return false;
    const auto valid_draw = [&](std::string_view digest) {
      return Block(
          base, 0x775, digest,
          {0x0A4, 0x0F8, 0x115, 0x131, 0x162, 0x167, 0x188, 0x1A9, 0x1CE,
           0x1EE, 0x231, 0x237, 0x275, 0x282, 0x289, 0x29E, 0x2A7, 0x2ED,
           0x311, 0x33D, 0x3A6, 0x3BF, 0x3C7, 0x3D6, 0x3F7, 0x3FD, 0x416,
           0x41D, 0x424, 0x434, 0x483, 0x4EB, 0x4F9, 0x52F, 0x53D, 0x573,
           0x581, 0x5B7, 0x5C5, 0x721, 0x736, 0x741});
    };
    if (!valid_draw("90fe8c0405296ddf75d1fec0f9c156b0c6b05dde154a3cf14fe4cca19c"
                    "f63146") &&
        !valid_draw("16058b885180a75643933a859228f399333eee874d20f39a70403bbb0e"
                    "9f86ad") &&
        !valid_draw(
            "2f285dac41666406a00ec364473d6270cd179ea26a5491fd8382b1ec2191bfcf"))
      return false;
    const auto art = base + 0xCDF;
    for (int pose = 0; pose < 14; ++pose) {
      const auto ptr = rom_.ReadWord(SnesToPc(base + 0xBE3 + pose * 2));
      if (!ptr.ok() || *ptr != ((art + pose * 896) & 0xffff))
        return false;
    }
    return Block(base + 0x775, 0x46E,
                 "eb9d20e67fed31f83cfa7af71f912b8240955a1ac0c15af432dd6a40c4dc7"
                 "f5b") &&
           Block(base + 0xBFF, 0xE0,
                 "dc9305beb64ada2bc2a0b16e1a58ee697df109c759128a55b2ed41d68411e"
                 "b48") &&
           Block(art, 14 * 896,
                 "58e8ce903d685f833d0abeb32826afb0eb5848d66e08869f4853f12689e15"
                 "7e9");
  }

  bool HasFortressGraphics() const {
    for (const auto site : {0x028A97, 0x028D10, 0x0294E6})
      if (Target(site, 0x22) != 0x3A988A)
        return false;
    const auto reload = Target(0x028286, 0x22);
    // The Farore overlay lost one byte. All three reload sites must agree.
    if ((reload != 0x3A9924 && reload != 0x3A9923) ||
        Target(0x029BA7, 0x22) != reload || Target(0x0AEF48, 0x22) != reload)
      return false;
    const auto layout = fortress::ReadAbyssLayout(rom_);
    if (!layout)
      return false;
    return Target(0x3A988A, 0x22) == 0x00E031 &&
           Target(reload, 0x22) == 0x00E19B &&
           Target(0x00DA6F, 0x22) == 0x23FC00 &&
           Target(0x00E772, 0x22) == 0xA3FC16 &&
           Block(0x23FC00, 0x3D,
                 "915993a6fba37556f6c6bbd25c9b0d2e4033388c4557b6d9c4376a5ad90ff"
                 "7e1") &&
           Block(0x6F9700, 0x49,
                 "1bdba3f7b2617788489f04e3d2b283f8be826d0880e5ee651fd81f6c3ed2f"
                 "f5c") &&
           Block(0x6F9800, 0x8F,
                 "bab1141b643a3fa1a2f1c6c5e78b76b27ee9e847de37735794d0c40479628"
                 "3eb") &&
           fortress::MatchesBlock(rom_, fortress::kPair) &&
           fortress::MatchesBlock(rom_, layout->ghost) &&
           fortress::MatchesBlock(rom_, layout->knight) &&
           Target(0x6F988F, 0x5C) == 0x6BF000 &&
           Block(0x6BF000, 0x68,
                 "ba7393550578e109ae2d0576e1110ce8799bfa77ae9e610e58ed1866357dc"
                 "32e") &&
           Block(0x6BF0B0, 0xA4,
                 "8ba3537efec5f151f53cfa556a21b0ea7cf163add5f4926f87f2ca9548984"
                 "1a6") &&
           KnightReader() && GoriyaReader() && GhostReader();
  }

 private:
  bool Block(uint32_t address, size_t size, std::string_view sha,
             std::initializer_list<size_t> relative = {}) const {
    return fortress::MatchesBlock(rom_, {address, size, sha}, relative);
  }

  bool KnightReader() const {
    if (!Matches(0x069283 + 2 * 0x1D, {0xf8, 0xff}) ||
        !Matches(0x06FFF8, {0x22, 0x00, 0x80, 0x30, 0x60}) ||
        !Block(
            0x308000, 0x6E,
            "1124348f9df9aa2f3697cbcbc21bb726b26bc9d3608cf2cb0bbeccf19f3816bb"))
      return false;
    const auto actor = rom_.ReadLong(SnesToPc(0x30806E + 3 * 0x1D));
    // The live-project port has a shorter dispatch without the Castle
    // override. These two entry variants share the same Abyss renderer.
    if (actor.ok() && *actor == 0x30DDF0 &&
        Block(*actor, 30,
              "78edf0ab4216c791fa78cb86f877e163b71b83b16dacc4d536d0a9c03c71682"
              "3") &&
        Block(
            0x30E361, 91,
            "141e248cb31d4140f4f4dfdb08df97b4b75ecf87dd3dde72feea9c155c983ebb"))
      return KnightEmitter();
    if (!actor.ok() || (*actor >> 16) != 0x30 ||
        Target(*actor, 0x5c) != ((*actor + 4) | 0x800000) ||
        !Matches(*actor + 4,
                 {0x8b, 0x4b, 0xab, 0xbd, 0xd0, 0x0d, 0xc9, 0x06, 0xd0, 0x07,
                  0xbd, 0xf0, 0x0d, 0xc9, 0x0a, 0x90, 0x0d}) ||
        !Matches(*actor + 0x18, {0xb0, 0x08, 0xc0, 0xff, 0xf0, 0x0d}))
      return false;
    const auto draw = LocalTarget(*actor + 0x15, 0x20);
    return Block(draw, 0x55,
                 "bf68830263421996831b8422c7ddd0a9f8d346772638341818f6491e8ecf8"
                 "40f",
                 {0x22}) &&
           Matches(draw + 0x55, {0x22, 0xe7, 0x9a, 0x6f, 0x18, 0x60}) &&
           KnightEmitter();
  }

  bool KnightEmitter() const {
    return Block(0x6F9AE7, 0x3F,
                 "a78006f7b5f399e21952dd34c60750ed6fee04b2b05d12931deca4ea0fea7"
                 "98e") &&
           Block(0x6F995C, 0x59,
                 "88f75bfc0fee55b6ccb2197190af0b58d8f3de7d303ba046f755a571c07e3"
                 "9fe");
  }

  bool GoriyaReader() const {
    const auto actor = rom_.ReadLong(SnesToPc(0x30806E + 3 * 0x2C));
    if (!Matches(0x069283 + 2 * 0x2C, {0xf8, 0xff}) || !actor.ok() ||
        (*actor >> 16) != 0xB0 ||
        !Matches(*actor, {0x8b, 0x4b, 0xab, 0xbd, 0xd0, 0x0d, 0xc9, 0x06,
                          0xd0, 0x07, 0xbd, 0xf0, 0x0d, 0xc9, 0x0a, 0x90,
                          0x15, 0xbd, 0x30, 0x0e, 0xc9, 0x01, 0xf0, 0x0b}))
      return false;
    const auto body = LocalTarget(*actor + 0x18, 0x20);
    const auto selector = LocalTarget(body + 0x45, 0x20);
    if (selector != 0 && body == selector + 0x4F &&
        Block(selector, 0x4F,
              "2bc2e918d67277af2fa408d67a84a59116d85feeea21090ab9127ce74b3f47a"
              "b") &&
        Block(
            body, 0xDF,
            "dd957fde073bbc37bfe405d231a788159633130d524acd99e08d6f83f091e325",
            {0x46, 0x71, 0x87, 0x90}))
      return true;
    if (body == 0xB0DCBA &&
        Block(body, 0xDF,
              "e19afc4f0d1f301871c88ddbeb6cca0bca7ce20c19cbad1d4334abfc02d3ec3"
              "8") &&
        Block(
            0xB0DC6B, 0x4F,
            "2bc2e918d67277af2fa408d67a84a59116d85feeea21090ab9127ce74b3f47ab"))
      return true;
    return Block(body, 0xDF,
                 "2246fc0096e57e2bd4b3f0c7a779f9ac06dfe741262412a49848448da7a28"
                 "b5c",
                 {0x46, 0x71, 0x87, 0x90}) &&
           Matches(
               LocalTarget(body + 0x45, 0x20),
               {0x22, 0x00, 0x97, 0xef, 0xf0, 0x04, 0x38, 0xe9, 0xc0, 0x60});
  }

  bool GhostReader() const {
    // Verify prep, its slot helper and both draw sites together. Relocating
    // the bank-$31 routines also moves four long calls in the fast kernel.
    if (!Matches(0x06865B + 2 * 0xCD, {0xb9, 0x8e}) ||
        !Matches(0x068EB9, {0x22, 0x37, 0x80, 0x30, 0x60}) ||
        !Matches(0x069283 + 2 * 0xCD, {0xf8, 0xff}))
      return false;
    const auto prep = rom_.ReadLong(SnesToPc(0x30836B + 3 * 0xCD));
    const auto main = rom_.ReadLong(SnesToPc(0x30806E + 3 * 0xCD));
    if (!prep.ok() || !main.ok() || *prep != *main + 0x53 ||
        Target(*main, 0x5c) != 0xB3FB60)
      return false;
    if (*prep == 0x319721)
      return Block(*prep, 0x48,
                   "a5b78f4c17b1400483fb6fe3953ada98aa52a178a7218ac19200deb680b"
                   "55551") &&
             Block(0x35F800, 0x51,
                   "a9652a96285da79f1792b159c3749e0bbc41f02b08a58d64102e2807ec5"
                   "57c79") &&
             Block(0x33FB60, 0x4A0,
                   "243d881acde9c980fd952c2c296f9179e62f22f41b23646b2a09604c115"
                   "fadbf");
    if (*prep != 0x3195FB ||
        !Block(
            0x33FB60, 0x4A0,
            "b5d54b751ed44657e35c845f051096d3f210275c54ea896a4efa9454bc75a389"))
      return false;
    return (Block(*prep, 0x48,
                  "d968555b75ed05aa709f2f8eb3fe8cf6557b6f1a44cca5fb80e2a6c1f776"
                  "9199") &&
            Block(0x35F800, 0x51,
                  "a9652a96285da79f1792b159c3749e0bbc41f02b08a58d64102e2807ec55"
                  "7c79")) ||
           (Block(*prep, 0x48,
                  "20738ed317bea3b8f9b4e7717f43917ed798e7770f1879b2ad498200432c"
                  "99a6") &&
            Block(0x35F844, 0x58,
                  "4aab61eb4c33853d3316e44c3ca79b83f624613b2de61c5c1afcc4fb931c"
                  "dd60"));
  }
  template <size_t N>
  bool Matches(uint32_t address, const uint8_t (&bytes)[N]) const {
    if (address > 0xffffff || (address & 0x8000) == 0 ||
        (address >> 16) == 0x7e || (address >> 16) == 0x7f ||
        (address & 0xffff) + N > 0x10000)
      return false;
    const auto pc = SnesToPc(address & 0x7fffff);
    return pc + N <= rom_.size() &&
           std::equal(std::begin(bytes), std::end(bytes),
                      rom_.vector().begin() + pc);
  }

  uint32_t Target(uint32_t address, uint8_t opcode) const {
    if (!Matches(address, {opcode}) || (address & 0xffff) > 0xfffc)
      return 0;
    const auto dest = rom_.ReadLong(SnesToPc(address & 0x7fffff) + 1);
    return dest.ok() ? *dest : 0;
  }

  uint32_t LocalTarget(uint32_t address, uint8_t opcode) const {
    if (!Matches(address, {opcode}) || (address & 0xffff) > 0xfffd)
      return 0;
    const auto dest = rom_.ReadWord(SnesToPc(address & 0x7fffff) + 1);
    return dest.ok() ? (address & 0xff0000) | *dest : 0;
  }

  uint32_t Loader(uint32_t initial, uint32_t scroll, uint32_t tail) const {
    const auto entry = Target(initial, 0x22);
    if (!entry || entry != Target(scroll, 0x22) ||
        !Matches(entry + tail - 1, {0x68, 0x5c}))
      return 0;
    return Target(entry + tail, 0x5c);
  }
  const Rom& rom_;
};

// Order picks the guard window. The two layouts are kept separately so
// changing a single guard into another sprite cannot pass a count check.
bool MatchesCastleRoom(const Rom& rom, int room,
                       std::span<const uint8_t> placements) {
  switch (room) {
    case 0x57:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1D, 0x1D, 0x43, 0x43, 0x43, 0x6F, 0x6F}) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x1D, 0x43, 0x43, 0x6F, 0x6F});
    case 0x58:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1D, 0x1D, 0x44, 0x44, 0x43, 0x6F, 0x6F}) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x1D, 0x44, 0x43, 0x6F, 0x6F});
    case 0x70:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1D, 0x1D, 0x43, 0x43, 0x6F, 0x6F, 0x6D}) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x1D, 0x43, 0x43, 0x6F, 0x6F, 0x6D});
    case 0x71:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1E, 0x1D, 0x1D, 0x6A, 0x43, 0x43, 0x6F}) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x1E, 0x1D, 0x6A, 0x43, 0x6F});
    case 0x72:
      return fortress::RosterMatches(rom, room, placements,
                                     {0x48, 0x43, 0xE4, 0x1D, 0x1D, 0x6F, 0x6E},
                                     true) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x48, 0x43, 0xE4, 0x1D, 0x6F, 0x6E},
                                     true);
    case 0x81:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1D, 0x1D, 0x43, 0x43, 0x43, 0x6A, 0x6A}) ||
             fortress::RosterMatches(rom, room, placements, {0x1D, 0x43, 0x6A});
    case 0x82:
      return fortress::RosterMatches(
                 rom, room, placements,
                 {0x1D, 0x1D, 0x43, 0x43, 0x43, 0x6F, 0x6F}) ||
             fortress::RosterMatches(rom, room, placements,
                                     {0x1D, 0x43, 0x43, 0x6F, 0x6F});
    default:
      return false;
  }
}

bool ApplyCompiledRoomSheets(const Rom& rom, int room, uint8_t group,
                             std::array<uint8_t, 4>& sheets) {
  const RoomSheetReader reader(rom);
  if (room == 0x00B && group == 0x75 && sheets[2] == 0x98 &&
      reader.HasCannonSheet())
    sheets[2] = 0xA1;
  if ((room == 0x0AB || room == 0x0E9) && group == 0x59 && sheets[2] == 0x9A &&
      reader.HasShipSheet())
    sheets[2] = 0x8F;
  if (room == 0x13D && group == 0x77 && sheets[3] == 0xAB &&
      reader.HasSlot3Loader())
    sheets[3] = 0xC5;
  if (room != 0x00C || group != 0x7A)
    return false;
  if (sheets[3] == 0xC5 && reader.HasSlot3Loader())
    sheets[3] = 0x8E;
  if (sheets[2] != 0x98 || !reader.HasSparkDraw())
    return false;
  sheets[2] = 0x92;
  return true;
}

absl::StatusOr<int> ParseHexOrInt(const json& value, std::string_view field) {
  if (value.is_number_integer()) {
    return value.get<int>();
  }
  if (!value.is_string()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "sprite_requirements: '%s' must be an integer or hex string", field));
  }
  std::string text = value.get<std::string>();
  size_t pos = 0;
  while (pos < text.size() &&
         std::isspace(static_cast<unsigned char>(text[pos]))) {
    ++pos;
  }
  text = text.substr(pos);
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.pop_back();
  }
  if (text.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: '%s' is empty", field));
  }
  int base = 10;
  std::string digits = text;
  if (digits[0] == '$') {
    base = 16;
    digits.erase(digits.begin());
  } else if (digits.size() >= 2 && digits[0] == '0' &&
             (digits[1] == 'x' || digits[1] == 'X')) {
    base = 16;
    digits = digits.substr(2);
  }
  if (digits.empty()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "sprite_requirements: invalid value '%s' for '%s'", text, field));
  }
  try {
    size_t consumed = 0;
    const int parsed = std::stoi(digits, &consumed, base);
    if (consumed != digits.size()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "sprite_requirements: invalid value '%s' for '%s'", text, field));
    }
    return parsed;
  } catch (const std::exception&) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "sprite_requirements: invalid value '%s' for '%s'", text, field));
  }
}

absl::StatusOr<uint8_t> ParseByte(const json& value, std::string_view field) {
  auto parsed = ParseHexOrInt(value, field);
  if (!parsed.ok()) {
    return parsed.status();
  }
  if (*parsed < 0 || *parsed > 0xFF) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: '%s' value %d out of byte range",
                        field, *parsed));
  }
  return static_cast<uint8_t>(*parsed);
}

absl::StatusOr<SpriteRequirementScope> ParseScope(const json& value,
                                                  std::string_view field) {
  if (!value.is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: '%s' must be a string", field));
  }
  const std::string s = value.get<std::string>();
  if (s == "both")
    return SpriteRequirementScope::kBoth;
  if (s == "ow" || s == "overworld")
    return SpriteRequirementScope::kOverworld;
  if (s == "dungeon")
    return SpriteRequirementScope::kDungeon;
  return absl::InvalidArgumentError(absl::StrFormat(
      "sprite_requirements: unknown scope '%s' in '%s'", s, field));
}

absl::StatusOr<SpriteRequirementKind> ParseKind(const json& value) {
  if (!value.is_string()) {
    return absl::InvalidArgumentError(
        "sprite_requirements: 'kind' must be a string");
  }
  const std::string k = value.get<std::string>();
  if (k == "static_sheet")
    return SpriteRequirementKind::kStaticSheet;
  if (k == "page0")
    return SpriteRequirementKind::kPage0;
  if (k == "dynamic_vram")
    return SpriteRequirementKind::kDynamicVram;
  return absl::InvalidArgumentError(
      absl::StrFormat("sprite_requirements: unknown kind '%s'", k));
}

absl::StatusOr<std::vector<uint8_t>> ParseByteArray(const json& arr,
                                                    std::string_view field) {
  if (!arr.is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: '%s' must be an array", field));
  }
  std::vector<uint8_t> out;
  out.reserve(arr.size());
  for (const auto& item : arr) {
    auto b = ParseByte(item, field);
    if (!b.ok())
      return b.status();
    out.push_back(*b);
  }
  return out;
}

absl::StatusOr<SpriteDynamicVramInfo> ParseDynamicVramInfo(const json& dyn) {
  if (!dyn.is_object())
    return absl::InvalidArgumentError("dynamic_vram must be an object");
  SpriteDynamicVramInfo info;
  for (auto [field, slots] : {std::pair{"reads_slots", &info.reads_slots},
                              std::pair{"vram_slots", &info.vram_slots},
                              std::pair{"full_slots", &info.full_slots}}) {
    if (!dyn.contains(field))
      continue;
    auto values =
        ParseByteArray(dyn[field], absl::StrCat("dynamic_vram.", field));
    if (!values.ok())
      return values.status();
    if (std::any_of(values->begin(), values->end(),
                    [](auto slot) { return slot > 3; }))
      return absl::InvalidArgumentError(
          absl::StrCat("dynamic_vram.", field, " expects slots 0 to 3"));
    *slots = std::move(*values);
  }
  if (dyn.contains("tiles")) {
    auto tiles = ParseByteArray(dyn["tiles"], "dynamic_vram.tiles");
    if (!tiles.ok())
      return tiles.status();
    info.tiles = std::move(*tiles);
  }
  if (dyn.contains("boss_dma") && !dyn["boss_dma"].is_boolean())
    return absl::InvalidArgumentError("dynamic_vram.boss_dma must be boolean");
  info.boss_dma = dyn.value("boss_dma", false);
  return info;
}

absl::StatusOr<std::vector<int>> ParseIntArray(const json& arr,
                                               std::string_view field) {
  if (!arr.is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: '%s' must be an array", field));
  }
  std::vector<int> out;
  out.reserve(arr.size());
  for (const auto& item : arr) {
    auto v = ParseHexOrInt(item, field);
    if (!v.ok())
      return v.status();
    out.push_back(*v);
  }
  return out;
}

absl::StatusOr<SpriteSlotRequirement> ParseSlotRequirement(
    const json& slot_val, const json& sheets_val, std::string_view field) {
  auto slot = ParseByte(slot_val, field);
  if (!slot.ok())
    return slot.status();
  if (*slot > 3) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "sprite_requirements: '%s' slot %d outside 0..3", field, *slot));
  }
  auto sheets = ParseByteArray(sheets_val, field);
  if (!sheets.ok())
    return sheets.status();
  return SpriteSlotRequirement{*slot, std::move(*sheets)};
}

std::string ReadTextFileIfExists(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return {};
  }
  std::ifstream in(path);
  if (!in.is_open()) {
    return {};
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

SpriteRuntimeContracts ParseRuntimeContracts(
    const std::filesystem::path& code_root) {
  SpriteRuntimeContracts contracts;
  if (code_root.empty()) {
    return contracts;
  }

  const auto sprites = code_root / "Sprites";
  contracts.assignments = ReadSpriteBuildAssignments(code_root);
  const auto resolver =
      ReadTextFileIfExists(sprites / "sprite_sheet_b0_slot.asm");
  const auto b0 = resolver.find("Sprite_SheetB0_GetChrSlotOffset:");
  const auto shared_lookup = resolver.find("Sprite_FindSheetChrBase:", b0);
  const bool generic = shared_lookup != std::string::npos &&
                       resolver.find("LDA.b #$3D", b0) < shared_lookup &&
                       resolver.find("CMP.l $00DB58, X : BEQ .slot1",
                                     shared_lookup) != std::string::npos;
  if (b0 != std::string::npos &&
      (generic || resolver.find("$00DB58, X : CMP.b #$3D : BEQ .slot1", b0) !=
                      std::string::npos)) {
    const auto calls_resolver = [&](const char* file) {
      const auto source = ReadTextFileIfExists(sprites / "Enemies" / file);
      return source.find("JSL Sprite_SheetB0_GetChrSlotOffset|$800000") !=
             std::string::npos;
    };
    contracts.first_b0_readers.set(0xCC, calls_resolver("booki.asm"));
    contracts.first_b0_readers.set(0xCD, calls_resolver("thunder_ghost.asm"));
  }

  // !GirlMakuArea = $5A in Core/symbols.asm
  if (std::string sym_txt =
          ReadTextFileIfExists(code_root / "Core" / "symbols.asm");
      !sym_txt.empty()) {
    std::smatch m;
    static const std::regex kGirlMakuRe(
        R"(!GirlMakuArea\s*=\s*\$([0-9A-Fa-f]{2}))");
    if (std::regex_search(sym_txt, m, kGirlMakuRe)) {
      contracts.girl_maku_area = std::stoi(m[1].str(), nullptr, 16);
    }
  }

  // SeaZoraCast_OwAreaTable in Sprites/NPCs/sea_zora_cast.asm
  if (std::string szc_txt = ReadTextFileIfExists(code_root / "Sprites" /
                                                 "NPCs" / "sea_zora_cast.asm");
      !szc_txt.empty()) {
    const size_t start = szc_txt.find("SeaZoraCast_OwAreaTable:");
    const size_t end = szc_txt.find("SeaZoraCast_OwAreaTableEnd:", start);
    if (start != std::string::npos && end != std::string::npos && end > start) {
      const std::string block = szc_txt.substr(start, end - start);
      static const std::regex kEntryRe(
          R"(db\s+\$([0-9A-Fa-f]{2}),\s*!Sub_SeaZora_)");
      std::vector<int> parsed;
      for (std::sregex_iterator it(block.begin(), block.end(), kEntryRe), last;
           it != last; ++it) {
        const int area = std::stoi((*it)[1].str(), nullptr, 16);
        if (std::find(parsed.begin(), parsed.end(), area) == parsed.end()) {
          parsed.push_back(area);
        }
      }
      if (!parsed.empty()) {
        contracts.sea_zora_cast_ow_areas = std::move(parsed);
      }
    }
  }

  // EonOwl_ArrivalSheet in Sprites/NPCs/eon_owl.asm
  if (std::string eo_txt =
          ReadTextFileIfExists(code_root / "Sprites" / "NPCs" / "eon_owl.asm");
      !eo_txt.empty()) {
    const size_t start = eo_txt.find("EonOwl_ArrivalSheet:");
    if (start != std::string::npos) {
      const std::string tail = eo_txt.substr(start, 512);
      static const std::regex kSsRe(
          R"(\$0AA3\s*:\s*CMP\.b\s+#\$([0-9A-Fa-f]{2}))");
      static const std::regex kAreaRe(
          R"(\$8A\s*:\s*CMP\.b\s+#\$([0-9A-Fa-f]{2}))");
      static const std::regex kSheetRe(R"(LDY\.b\s+#\$([0-9A-Fa-f]{2}))");
      std::smatch m_ss, m_area, m_sheet;
      if (std::regex_search(tail, m_ss, kSsRe) &&
          std::regex_search(tail, m_area, kAreaRe) &&
          std::regex_search(tail, m_sheet, kSheetRe)) {
        contracts.eon_owl_spriteset =
            static_cast<uint8_t>(std::stoi(m_ss[1].str(), nullptr, 16));
        contracts.eon_owl_area = std::stoi(m_area[1].str(), nullptr, 16);
        contracts.eon_owl_slot = 0;
        contracts.eon_owl_sheet =
            static_cast<uint8_t>(std::stoi(m_sheet[1].str(), nullptr, 16) +
                                 kSpriteBlocksetGlobalSheetBase);
      }
    }
  }

  return contracts;
}

bool MatchesOverrideCondition(const SpriteOverrideCondition& when,
                              const SpriteLocationContext& ctx,
                              const SpriteRuntimeContracts& contracts) {
  if (when.scope.has_value() && *when.scope != SpriteRequirementScope::kBoth &&
      *when.scope != ctx.scope) {
    return false;
  }
  if (!when.context_ids.empty() &&
      std::find(when.context_ids.begin(), when.context_ids.end(),
                ctx.context_id) == when.context_ids.end()) {
    return false;
  }
  if (when.context_min.has_value() && ctx.context_id < *when.context_min) {
    return false;
  }
  if (when.context_max.has_value() && ctx.context_id > *when.context_max) {
    return false;
  }
  if (!when.phases.empty() && std::find(when.phases.begin(), when.phases.end(),
                                        ctx.phase) == when.phases.end()) {
    return false;
  }
  if (!when.subtypes.empty() &&
      (!ctx.actor_subtype ||
       !std::ranges::contains(when.subtypes, *ctx.actor_subtype)))
    return false;
  if (!when.spr_gfx.empty() &&
      std::find(when.spr_gfx.begin(), when.spr_gfx.end(),
                ctx.effective_spr_gfx) == when.spr_gfx.end()) {
    return false;
  }
  if (when.loaded_slot_not_in.has_value()) {
    const auto& cond = *when.loaded_slot_not_in;
    if (cond.slot >= 4) {
      return false;
    }
    const uint8_t loaded = ctx.effective_sheets[cond.slot];
    if (std::find(cond.allowed_sheets.begin(), cond.allowed_sheets.end(),
                  loaded) != cond.allowed_sheets.end()) {
      return false;
    }
  }
  if (!when.contract_area.empty()) {
    int target_area = -1;
    if (when.contract_area == "girl_maku_area") {
      target_area = contracts.girl_maku_area;
    }
    if (ctx.context_id != target_area) {
      return false;
    }
  }
  if (!when.contract_area_set.empty()) {
    if (when.contract_area_set == "sea_zora_cast_ow_areas") {
      if (std::find(contracts.sea_zora_cast_ow_areas.begin(),
                    contracts.sea_zora_cast_ow_areas.end(),
                    ctx.context_id) == contracts.sea_zora_cast_ow_areas.end()) {
        return false;
      }
    } else {
      return false;
    }
  }
  return true;
}

const SpriteRequirementOverride* FindOverride(
    const SpriteRequirementEntry& entry, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog& catalog) {
  for (const auto& ov : entry.overrides) {
    if ((ov.when.needs_castle_upload ||
         (entry.id == 0x1D && ov.name.starts_with("Darknut_CastleGuards"))) &&
        (!ctx.castle_upload || (ctx.actor_subtype && *ctx.actor_subtype != 0)))
      continue;
    // MinecartGate_Dispatch shares $B7 with the web and keeps the original
    // Blind Maiden in $0BB, even for subtypes 5 and 6.
    if (entry.id == 0xB7 && ov.name == "MinecartGate" &&
        (ctx.scope != SpriteRequirementScope::kDungeon ||
         ctx.context_id == 0xBB ||
         (ov.when.subtypes.empty() && ctx.actor_subtype &&
          *ctx.actor_subtype != 5 && *ctx.actor_subtype != 6)))
      continue;
    if (MatchesOverrideCondition(ov.when, ctx, catalog.contracts()))
      return &ov;
  }
  return nullptr;
}

bool ContainsByte(const std::vector<uint8_t>& vec, uint8_t value) {
  return std::find(vec.begin(), vec.end(), value) != vec.end();
}

absl::Status ParseSpecificTilesArray(
    const json& arr, bool is_static_sheet,
    const std::optional<SpriteSlotRequirement>& primary,
    const std::optional<SpriteSlotRequirement>& alt_slot,
    std::vector<SpriteSpecificTiles>* out) {
  for (const auto& st : arr) {
    if (!st.is_object() || !st.contains("slot") || !st.contains("tiles")) {
      return absl::InvalidArgumentError(
          "sprite_requirements: invalid specific_tiles entry");
    }
    auto slot = ParseByte(st["slot"], "specific_tiles[].slot");
    if (!slot.ok())
      return slot.status();
    auto tiles = ParseByteArray(st["tiles"], "specific_tiles[].tiles");
    if (!tiles.ok())
      return tiles.status();
    if (st.contains("additional_read") && !st["additional_read"].is_boolean()) {
      return absl::InvalidArgumentError("Expected a boolean additional_read");
    }
    const bool extra = st.value("additional_read", false);
    if (extra && (!is_static_sheet || !primary || primary->slot == *slot ||
                  alt_slot || tiles->empty() ||
                  std::ranges::any_of(
                      *tiles, [&](auto tile) { return tile / 64 != *slot; }))) {
      return absl::InvalidArgumentError("Invalid additional sprite read");
    }
    out->push_back(SpriteSpecificTiles{*slot, std::move(*tiles), extra});
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<SpriteRequirementsCatalog> SpriteRequirementsCatalog::ParseJson(
    std::string_view json_text, const std::filesystem::path& code_root,
    std::string_view source_path) {
  const json doc = json::parse(json_text.begin(), json_text.end(),
                               /*cb=*/nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object()) {
    return absl::InvalidArgumentError(
        "sprite_requirements: invalid JSON object");
  }
  if (!doc.contains("schema") || !doc["schema"].is_string() ||
      doc["schema"].get<std::string>() != kSpriteRequirementsSchemaV1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("sprite_requirements: expected schema '%s'",
                        kSpriteRequirementsSchemaV1));
  }
  if (!doc.contains("sprites") || !doc["sprites"].is_array()) {
    return absl::InvalidArgumentError(
        "sprite_requirements: missing 'sprites' array");
  }

  SpriteRequirementsCatalog catalog;
  catalog.source_path_ = std::string(source_path);
  catalog.is_project_catalog_ = true;
  catalog.contracts_ = ParseRuntimeContracts(code_root);

  for (const auto& item : doc["sprites"]) {
    if (!item.is_object()) {
      return absl::InvalidArgumentError(
          "sprite_requirements: each sprite entry must be an object");
    }
    if (!item.contains("id") || !item.contains("kind")) {
      return absl::InvalidArgumentError(
          "sprite_requirements: sprite entry missing 'id' or 'kind'");
    }
    SpriteRequirementEntry entry;
    auto id = ParseByte(item["id"], "sprites[].id");
    if (!id.ok())
      return id.status();
    entry.id = *id;
    entry.name = item.value("name", absl::StrFormat("Sprite_0x%02X", entry.id));

    auto kind = ParseKind(item["kind"]);
    if (!kind.ok())
      return kind.status();
    entry.kind = *kind;

    if (item.contains("scope") && !item["scope"].is_null()) {
      auto scope = ParseScope(item["scope"], "sprites[].scope");
      if (!scope.ok())
        return scope.status();
      entry.scope = *scope;
    }

    if (entry.kind == SpriteRequirementKind::kStaticSheet) {
      if (!item.contains("slot") || item["slot"].is_null() ||
          !item.contains("allowed_sheets")) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "sprite_requirements: static_sheet sprite 0x%02X missing slot or "
            "allowed_sheets",
            entry.id));
      }
      auto primary = ParseSlotRequirement(item["slot"], item["allowed_sheets"],
                                          "sprites[].slot");
      if (!primary.ok())
        return primary.status();
      entry.primary = std::move(*primary);
    }

    if (item.contains("alt_slot") && !item["alt_slot"].is_null()) {
      const auto& alt = item["alt_slot"];
      if (!alt.is_object() || !alt.contains("slot") ||
          !alt.contains("allowed_sheets")) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "sprite_requirements: sprite 0x%02X has invalid alt_slot",
            entry.id));
      }
      auto parsed_alt = ParseSlotRequirement(alt["slot"], alt["allowed_sheets"],
                                             "sprites[].alt_slot");
      if (!parsed_alt.ok())
        return parsed_alt.status();
      entry.alt_slot = std::move(*parsed_alt);
    }

    if (item.contains("palette_row") && !item["palette_row"].is_null()) {
      auto row = ParseByte(item["palette_row"], "sprites[].palette_row");
      if (!row.ok())
        return row.status();
      entry.palette_row = *row;
    }
    if (item.contains("oam_tiles_max") && !item["oam_tiles_max"].is_null()) {
      auto oam =
          ParseHexOrInt(item["oam_tiles_max"], "sprites[].oam_tiles_max");
      if (!oam.ok())
        return oam.status();
      entry.oam_tiles_max = *oam;
    }
    if (item.contains("world_gate") && !item["world_gate"].is_null()) {
      auto wg = ParseByte(item["world_gate"], "sprites[].world_gate");
      if (!wg.ok())
        return wg.status();
      entry.world_gate = *wg;
    }

    if (item.contains("dynamic_vram") && !item["dynamic_vram"].is_null()) {
      auto info = ParseDynamicVramInfo(item["dynamic_vram"]);
      if (!info.ok())
        return info.status();
      entry.dynamic_vram = std::move(*info);
    }

    if (item.contains("specific_tiles") && item["specific_tiles"].is_array()) {
      const auto st_status = ParseSpecificTilesArray(
          item["specific_tiles"],
          entry.kind == SpriteRequirementKind::kStaticSheet, entry.primary,
          entry.alt_slot, &entry.specific_tiles);
      if (!st_status.ok())
        return st_status;
    }

    for (const std::string_view field : {"overrides", "castle_uploads"}) {
      if (!item.contains(field))
        continue;
      const bool needs_castle = field == "castle_uploads";
      if (!item[field].is_array() ||
          (needs_castle && (entry.id != 0x1D || item[field].empty())))
        return absl::InvalidArgumentError("Invalid sprite upload declarations");
      for (const auto& ov : item[field]) {
        if (!ov.is_object() || !ov.contains("when") ||
            !ov["when"].is_object()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "sprite_requirements: sprite 0x%02X override missing 'when'",
              entry.id));
        }
        SpriteRequirementOverride parsed_ov;
        parsed_ov.when.needs_castle_upload = needs_castle;
        const auto& when = ov["when"];
        if (when.contains("scope") && !when["scope"].is_null()) {
          auto scope = ParseScope(when["scope"], "overrides[].when.scope");
          if (!scope.ok())
            return scope.status();
          parsed_ov.when.scope = *scope;
        }
        if (when.contains("context_ids")) {
          auto ids = ParseIntArray(when["context_ids"],
                                   "overrides[].when.context_ids");
          if (!ids.ok())
            return ids.status();
          parsed_ov.when.context_ids = std::move(*ids);
        }
        if (when.contains("context_min") && !when["context_min"].is_null()) {
          auto v = ParseHexOrInt(when["context_min"],
                                 "overrides[].when.context_min");
          if (!v.ok())
            return v.status();
          parsed_ov.when.context_min = *v;
        }
        if (when.contains("context_max") && !when["context_max"].is_null()) {
          auto v = ParseHexOrInt(when["context_max"],
                                 "overrides[].when.context_max");
          if (!v.ok())
            return v.status();
          parsed_ov.when.context_max = *v;
        }
        if (when.contains("phases")) {
          auto ph = ParseIntArray(when["phases"], "overrides[].when.phases");
          if (!ph.ok())
            return ph.status();
          parsed_ov.when.phases = std::move(*ph);
        }
        if (when.contains("subtypes")) {
          auto values =
              ParseByteArray(when["subtypes"], "overrides[].when.subtypes");
          if (!values.ok())
            return values.status();
          if (values->empty() ||
              std::ranges::any_of(*values, [](uint8_t id) { return id > 31; }))
            return absl::InvalidArgumentError(
                "sprite_requirements: overrides[].when.subtypes requires "
                "values in 0..31");
          parsed_ov.when.subtypes = std::move(*values);
        }
        if (when.contains("spr_gfx")) {
          auto sg = ParseByteArray(when["spr_gfx"], "overrides[].when.spr_gfx");
          if (!sg.ok())
            return sg.status();
          parsed_ov.when.spr_gfx = std::move(*sg);
        }
        if (when.contains("loaded_slot_not_in") &&
            when["loaded_slot_not_in"].is_object()) {
          const auto& lsn = when["loaded_slot_not_in"];
          if (!lsn.contains("slot") || !lsn.contains("sheets")) {
            return absl::InvalidArgumentError(
                "sprite_requirements: invalid loaded_slot_not_in");
          }
          auto req =
              ParseSlotRequirement(lsn["slot"], lsn["sheets"],
                                   "overrides[].when.loaded_slot_not_in");
          if (!req.ok())
            return req.status();
          parsed_ov.when.loaded_slot_not_in = std::move(*req);
        }
        if (when.contains("contract_area") &&
            when["contract_area"].is_string()) {
          parsed_ov.when.contract_area =
              when["contract_area"].get<std::string>();
        }
        if (when.contains("contract_area_set") &&
            when["contract_area_set"].is_string()) {
          parsed_ov.when.contract_area_set =
              when["contract_area_set"].get<std::string>();
        }

        parsed_ov.exempt = ov.value("exempt", false);
        parsed_ov.unmapped = ov.value("unmapped", false);
        parsed_ov.name = ov.value("name", entry.name);
        parsed_ov.note = ov.value("note", "");
        if (!parsed_ov.exempt && !parsed_ov.unmapped) {
          if (ov.contains("slot") && !ov["slot"].is_null() &&
              ov.contains("allowed_sheets")) {
            auto primary = ParseSlotRequirement(
                ov["slot"], ov["allowed_sheets"], "overrides[].slot");
            if (!primary.ok())
              return primary.status();
            parsed_ov.primary = std::move(*primary);
          }
          if (ov.contains("alt_slot") && !ov["alt_slot"].is_null()) {
            const auto& alt = ov["alt_slot"];
            if (!alt.is_object() || !alt.contains("slot") ||
                !alt.contains("allowed_sheets")) {
              return absl::InvalidArgumentError(
                  "sprite_requirements: invalid override alt_slot");
            }
            auto parsed_alt = ParseSlotRequirement(
                alt["slot"], alt["allowed_sheets"], "overrides[].alt_slot");
            if (!parsed_alt.ok())
              return parsed_alt.status();
            parsed_ov.alt_slot = std::move(*parsed_alt);
          }
          if (ov.contains("specific_tiles")) {
            if (!parsed_ov.primary || !ov["specific_tiles"].is_array() ||
                ov["specific_tiles"].empty())
              return absl::InvalidArgumentError(
                  "Override tile masks require a sprite slot and a nonempty "
                  "list");
            const auto ov_st = ParseSpecificTilesArray(
                ov["specific_tiles"], parsed_ov.primary.has_value(),
                parsed_ov.primary, parsed_ov.alt_slot,
                &parsed_ov.specific_tiles);
            if (!ov_st.ok())
              return ov_st;
            std::bitset<4> slots;
            for (const auto& mask : parsed_ov.specific_tiles) {
              if (mask.slot >= slots.size() || slots.test(mask.slot) ||
                  (!mask.additional_read &&
                   mask.slot != parsed_ov.primary->slot &&
                   (!parsed_ov.alt_slot ||
                    mask.slot != parsed_ov.alt_slot->slot)) ||
                  mask.tiles.empty() ||
                  std::ranges::any_of(
                      mask.tiles, [&](auto t) { return t / 64 != mask.slot; }))
                return absl::InvalidArgumentError(
                    "Invalid or duplicate override tile mask");
              slots.set(mask.slot);
            }
            if (parsed_ov.primary->slot >= slots.size() ||
                !slots.test(parsed_ov.primary->slot))
              return absl::InvalidArgumentError(
                  "Missing primary override tile mask");
          }
        }
        // Exemptions waive a static sheet check. The sprite can still write
        // tiles, including the D4 Sea Urchin's eight slot-3 tiles.
        if (!parsed_ov.unmapped && ov.contains("dynamic_vram") &&
            !ov["dynamic_vram"].is_null()) {
          auto info = ParseDynamicVramInfo(ov["dynamic_vram"]);
          if (!info.ok())
            return info.status();
          parsed_ov.dynamic_vram = std::move(*info);
        }
        if (needs_castle &&
            (parsed_ov.when.scope != SpriteRequirementScope::kDungeon ||
             !parsed_ov.dynamic_vram.has_value() ||
             parsed_ov.dynamic_vram->tiles.size() != 84 ||
             parsed_ov.dynamic_vram->vram_slots != std::vector<uint8_t>{2, 3} ||
             !parsed_ov.dynamic_vram->full_slots.empty()))
          return absl::InvalidArgumentError("Invalid Castle upload footprint");
        entry.overrides.push_back(std::move(parsed_ov));
      }
    }

    catalog.entries_[entry.id] = std::move(entry);
  }

  return catalog;
}

absl::StatusOr<SpriteRequirementsCatalog>
SpriteRequirementsCatalog::LoadFromFile(
    const std::filesystem::path& json_path,
    const std::filesystem::path& code_root) {
  std::ifstream in(json_path);
  if (!in.is_open()) {
    return absl::NotFoundError(absl::StrFormat(
        "sprite_requirements: cannot open '%s'", json_path.string()));
  }
  std::ostringstream ss;
  ss << in.rdbuf();

  std::filesystem::path resolved_code_root = code_root;
  if (resolved_code_root.empty()) {
    // If json_path is <code_root>/Data/qa/sprite_requirements.json, infer
    // code_root from its parent hierarchy.
    const auto qa_dir = json_path.parent_path();
    const auto data_dir = qa_dir.parent_path();
    if (qa_dir.filename() == "qa" && data_dir.filename() == "Data") {
      resolved_code_root = data_dir.parent_path();
    }
  }
  return ParseJson(ss.str(), resolved_code_root, json_path.string());
}

SpriteRequirementsCatalog SpriteRequirementsCatalog::BuiltinVanillaFallback() {
  SpriteRequirementsCatalog catalog;
  catalog.source_path_ = "<builtin_vanilla>";
  catalog.is_project_catalog_ = false;
  for (const SpriteOamLayout* layout : SpriteOamRegistry::GetAllLayouts()) {
    if (layout == nullptr)
      continue;
    SpriteRequirementEntry entry;
    entry.id = layout->sprite_id;
    entry.name = layout->name ? layout->name : "";
    entry.kind = SpriteRequirementKind::kStaticSheet;
    entry.scope = SpriteRequirementScope::kBoth;
    entry.oam_tiles_max = static_cast<int>(layout->tiles.size());
    std::vector<uint8_t> allowed;
    for (uint8_t raw : layout->required_sheets) {
      if (raw != 0) {
        allowed.push_back(
            static_cast<uint8_t>(raw + kSpriteBlocksetGlobalSheetBase));
      }
    }
    if (!allowed.empty()) {
      entry.primary = SpriteSlotRequirement{0, std::move(allowed)};
    }
    catalog.entries_[entry.id] = std::move(entry);
  }
  return catalog;
}

const SpriteRequirementEntry* SpriteRequirementsCatalog::Find(
    uint8_t sprite_id) const {
  auto it = entries_.find(sprite_id);
  return it == entries_.end() ? nullptr : &it->second;
}

absl::StatusOr<SpriteRequirementsCatalog> LoadSpriteRequirementsFromFile(
    const std::filesystem::path& path, const std::filesystem::path& code_root) {
  return SpriteRequirementsCatalog::LoadFromFile(path, code_root);
}

absl::StatusOr<SpriteRequirementsCatalog> LoadSpriteRequirementsFromJson(
    std::string_view json_text, std::string_view source_path,
    const std::filesystem::path& code_root) {
  return SpriteRequirementsCatalog::ParseJson(json_text, code_root,
                                              source_path);
}

uint8_t DungeonEffectiveSprGfx(int room_id, uint8_t room_spriteset) {
  if (room_id == 0x00C9 && room_spriteset == 0x22) {
    return 0x22;
  }
  return static_cast<uint8_t>(room_spriteset + 0x40);
}

std::array<uint8_t, 4> RawSpritesetToGlobalSheets(
    const std::array<uint8_t, 4>& raw_bytes) {
  std::array<uint8_t, 4> out{};
  for (size_t i = 0; i < 4; ++i) {
    out[i] = raw_bytes[i] == 0
                 ? 0x00
                 : static_cast<uint8_t>(kSpriteBlocksetGlobalSheetBase +
                                        raw_bytes[i]);
  }
  return out;
}

absl::StatusOr<std::array<uint8_t, 4>> ReadSpriteBlocksetRaw(
    const Rom& rom, uint8_t effective_spr_gfx) {
  if (effective_spr_gfx >= kSpriteBlocksetTableCount) {
    return absl::OutOfRangeError(
        absl::StrFormat("effective sprite blockset 0x%02X outside 0x00..0x%02X",
                        effective_spr_gfx, kSpriteBlocksetTableCount - 1));
  }
  std::array<uint8_t, 4> raw{};
  const int pc =
      kSpriteBlocksetTablePc + static_cast<int>(effective_spr_gfx) * 4;
  for (int i = 0; i < 4; ++i) {
    auto b = rom.ReadByte(pc + i);
    if (!b.ok())
      return b.status();
    raw[i] = *b;
  }
  return raw;
}

std::array<uint8_t, 4> ApplyLoadTimeSheetOverrides(
    const std::array<uint8_t, 4>& raw_global_sheets,
    SpriteRequirementScope scope, int context_id, uint8_t effective_spr_gfx,
    std::span<const uint8_t> present_sprite_ids,
    const SpriteRuntimeContracts* contracts) {
  std::array<uint8_t, 4> eff = raw_global_sheets;
  const SpriteRuntimeContracts default_contracts;
  const SpriteRuntimeContracts& c =
      contracts != nullptr ? *contracts : default_contracts;

  // The compiler requires the whole row to be blank. Never hide a partial
  // edit or replace the actual values in a compiled cartridge.
  if (scope == SpriteRequirementScope::kOverworld &&
      effective_spr_gfx >= 0x33 && effective_spr_gfx <= 0x36 &&
      eff == std::array<uint8_t, 4>{}) {
    if (const auto& row = c.assignments.sea_rows[effective_spr_gfx - 0x33])
      eff = RawSpritesetToGlobalSheets(*row);
  }

  // 1. OW $40 ss=$18 + EonOwl ($0A) present -> Slot 0 = $B5.
  if (scope == SpriteRequirementScope::kOverworld &&
      context_id == c.eon_owl_area &&
      effective_spr_gfx == c.eon_owl_spriteset && c.eon_owl_slot < 4 &&
      std::find(present_sprite_ids.begin(), present_sprite_ids.end(), 0x0A) !=
          present_sprite_ids.end()) {
    eff[c.eon_owl_slot] = c.eon_owl_sheet;
  }

  // 2 & 3. D6 Goron Mines AntiKirby ($B2) slot-isolated overrides ($00A8/$00A9).
  if (scope == SpriteRequirementScope::kDungeon && effective_spr_gfx == 0x4A) {
    if (context_id == 0x00A8 && eff[3] == 0xC5) {
      eff[3] = 0xB2;
    } else if (context_id == 0x00A9 && eff[1] == 0x82) {
      eff[1] = 0xB2;
    }
  }

  // 4. D4 Zora Temple $0131 ss=$51 -> Slot 2 = $8F.
  if (scope == SpriteRequirementScope::kDungeon && context_id == 0x0131 &&
      effective_spr_gfx == 0x51) {
    eff[2] = 0x8F;
  }

  return eff;
}

absl::StatusOr<std::array<uint8_t, 4>> ResolveEffectiveSpriteSheets(
    const Rom& rom, SpriteRequirementScope scope, int context_id,
    uint8_t effective_spr_gfx, std::span<const uint8_t> present_sprite_ids,
    bool apply_oracle_load_overrides, const SpriteRuntimeContracts* contracts) {
  auto raw = ReadSpriteBlocksetRaw(rom, effective_spr_gfx);
  if (!raw.ok())
    return raw.status();
  const auto global = RawSpritesetToGlobalSheets(*raw);
  if (!apply_oracle_load_overrides) {
    return global;
  }
  auto effective =
      ApplyLoadTimeSheetOverrides(global, scope, context_id, effective_spr_gfx,
                                  present_sprite_ids, contracts);
  if (scope == SpriteRequirementScope::kOverworld && context_id == 0x87 &&
      effective_spr_gfx == 0x10 && contracts != nullptr &&
      contracts->assignments.sky_gate_swaps_87_to_09) {
    auto swapped = ReadSpriteBlocksetRaw(rom, 0x09);
    if (!swapped.ok())
      return swapped.status();
    effective = RawSpritesetToGlobalSheets(*swapped);
  }
  if (scope == SpriteRequirementScope::kDungeon)
    ApplyCompiledRoomSheets(rom, context_id, effective_spr_gfx, effective);
  return effective;
}

absl::StatusOr<SpriteLocationContext> BuildDungeonSpriteLocationContext(
    const Rom& rom, int room_id, uint8_t room_spriteset,
    std::span<const uint8_t> present_sprite_ids,
    bool apply_oracle_load_overrides, const SpriteRuntimeContracts* contracts) {
  SpriteLocationContext ctx;
  ctx.scope = SpriteRequirementScope::kDungeon;
  ctx.context_id = room_id;
  ctx.parent_id = room_id;
  ctx.phase = -1;
  ctx.effective_spr_gfx = DungeonEffectiveSprGfx(room_id, room_spriteset);
  auto raw = ReadSpriteBlocksetRaw(rom, ctx.effective_spr_gfx);
  if (!raw.ok())
    return raw.status();
  ctx.raw_sheets = RawSpritesetToGlobalSheets(*raw);
  ctx.effective_sheets =
      apply_oracle_load_overrides
          ? ApplyLoadTimeSheetOverrides(ctx.raw_sheets, ctx.scope,
                                        ctx.context_id, ctx.effective_spr_gfx,
                                        present_sprite_ids, contracts)
          : ctx.raw_sheets;
  if (apply_oracle_load_overrides) {
    ctx.spark_slot2_draw = ApplyCompiledRoomSheets(
        rom, room_id, ctx.effective_spr_gfx, ctx.effective_sheets);
    ctx.castle_upload =
        ctx.effective_spr_gfx == (room_id == 0x70 ? 0x41 : 0x61) &&
        ctx.raw_sheets == std::array<uint8_t, 4>{0xB9, 0xBC, 0x8F, 0xC5} &&
        ctx.raw_sheets == ctx.effective_sheets &&
        MatchesCastleRoom(rom, room_id, present_sprite_ids) &&
        RoomSheetReader(rom).HasCastleGraphics();
  }
  return ctx;
}

absl::StatusOr<SpriteLocationContext> BuildOverworldSpriteLocationContext(
    const Rom& rom, int map_id, int parent_id, int phase, uint8_t spr_gfx,
    std::span<const uint8_t> present_sprite_ids,
    bool apply_oracle_load_overrides, const SpriteRuntimeContracts* contracts) {
  SpriteLocationContext ctx;
  ctx.scope = SpriteRequirementScope::kOverworld;
  ctx.context_id = map_id;
  ctx.parent_id = parent_id;
  ctx.phase = phase;
  ctx.effective_spr_gfx = spr_gfx;
  ctx.fixed_whirlpool_draw = apply_oracle_load_overrides &&
                             HasFixedWhirlpoolDraw(rom, map_id, phase, spr_gfx);
  auto raw = ReadSpriteBlocksetRaw(rom, ctx.effective_spr_gfx);
  if (!raw.ok())
    return raw.status();
  ctx.raw_sheets = RawSpritesetToGlobalSheets(*raw);
  auto effective = ResolveEffectiveSpriteSheets(
      rom, ctx.scope, ctx.context_id, ctx.effective_spr_gfx, present_sprite_ids,
      apply_oracle_load_overrides, contracts);
  if (!effective.ok())
    return effective.status();
  ctx.effective_sheets = *effective;
  return ctx;
}

SpriteLoadEvaluation EvaluateSpriteLocationLoad(
    uint8_t sprite_id, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog) {
  SpriteLoadEvaluation eval;
  eval.sprite_id = sprite_id;

  // Legacy vanilla fallback when no project catalog is supplied.
  if (catalog == nullptr || !catalog->is_project_catalog()) {
    const SpriteOamLayout* layout = SpriteOamRegistry::GetLayout(sprite_id);
    if (layout == nullptr) {
      eval.status = SpriteLoadStatus::kSatisfied;
      eval.resolved_name = absl::StrFormat("Sprite_0x%02X", sprite_id);
      return eval;
    }
    eval.resolved_name = layout->name ? layout->name : "";
    eval.oam_tiles_max = static_cast<int>(layout->tiles.size());
    std::vector<uint8_t> required_global;
    for (uint8_t raw : layout->required_sheets) {
      if (raw != 0) {
        required_global.push_back(
            static_cast<uint8_t>(raw + kSpriteBlocksetGlobalSheetBase));
      }
    }
    if (required_global.empty()) {
      eval.status = SpriteLoadStatus::kSatisfied;
      return eval;
    }
    // Legacy SpriteOamLayout stores an unordered list of required sheets.
    std::vector<uint8_t> missing;
    for (uint8_t sheet : required_global) {
      if (std::find(ctx.effective_sheets.begin(), ctx.effective_sheets.end(),
                    sheet) == ctx.effective_sheets.end()) {
        missing.push_back(sheet);
      }
    }
    if (missing.empty()) {
      eval.status = SpriteLoadStatus::kSatisfied;
      eval.matched_slot = 0;
    } else {
      eval.status = SpriteLoadStatus::kMissingSheet;
      eval.expected_primary = SpriteSlotRequirement{0, std::move(missing)};
      eval.actual_primary_sheet = ctx.effective_sheets[0];
      eval.diagnostic_code = "SPR-GFX-001";
    }
    return eval;
  }

  const SpriteRequirementEntry* entry = catalog->Find(sprite_id);
  if (entry == nullptr) {
    eval.status = SpriteLoadStatus::kUnmapped;
    eval.resolved_name = absl::StrFormat("Unknown_0x%02X", sprite_id);
    eval.diagnostic_code = "SPR-GFX-002";
    return eval;
  }

  eval.resolved_name = entry->name;
  eval.oam_tiles_max = entry->oam_tiles_max;
  eval.palette_row = entry->palette_row;
  eval.world_gate = entry->world_gate;
  if (entry->world_gate.has_value() && ctx.saved_world.has_value() &&
      *ctx.saved_world != *entry->world_gate) {
    eval.world_gate_mismatch = true;
  }

  std::optional<SpriteSlotRequirement> primary = entry->primary;
  std::optional<SpriteSlotRequirement> alt_slot = entry->alt_slot;
  const auto* ov = FindOverride(*entry, ctx, *catalog);
  if (!ov && sprite_id == 0xBA &&
      ctx.scope == SpriteRequirementScope::kOverworld &&
      ctx.fixed_whirlpool_draw && entry->name == "Whirlpool" &&
      entry->kind == SpriteRequirementKind::kStaticSheet && primary &&
      primary->slot == 3 && entry->scope != SpriteRequirementScope::kDungeon) {
    eval.status = SpriteLoadStatus::kExemptPage0;
    eval.note = "Whirlpool uses fixed sheet $7A, page 0, tile $EE";
    return eval;
  }
  if (ov) {
    eval.matched_override = true;
    eval.note = ov->note;
    if (!ov->name.empty())
      eval.resolved_name = ov->name;
    if (ov->unmapped) {
      eval.status = SpriteLoadStatus::kUnmapped;
      eval.diagnostic_code = "SPR-GFX-002";
      return eval;
    }
    if (ov->dynamic_vram) {
      eval.status = SpriteLoadStatus::kExemptDynamic;
      return eval;
    }
    if (ov->exempt) {
      eval.status = SpriteLoadStatus::kExemptOverride;
      return eval;
    }
    if (ov->primary)
      primary = ov->primary;
    alt_slot = ov->alt_slot;
  }
  if (!ov || !ov->primary) {
    if (entry->kind == SpriteRequirementKind::kPage0) {
      eval.status = SpriteLoadStatus::kExemptPage0;
      return eval;
    }
    if (entry->kind == SpriteRequirementKind::kDynamicVram) {
      eval.status = SpriteLoadStatus::kExemptDynamic;
      return eval;
    }
  }

  // These two routines select the first $B0 in the stored group, before
  // loading the graphics at that position. Preserve contextual exemptions.
  if (!eval.matched_override && primary &&
      ContainsByte(primary->allowed_sheets, 0xB0) &&
      catalog->contracts().first_b0_readers.test(sprite_id)) {
    const auto pos =
        std::find(ctx.raw_sheets.begin(), ctx.raw_sheets.end(), 0xB0);
    if (pos != ctx.raw_sheets.end()) {
      primary = SpriteSlotRequirement{
          static_cast<uint8_t>(pos - ctx.raw_sheets.begin()), {0xB0}};
      alt_slot.reset();
    }
  }
  if (sprite_id == 0x5C && ctx.spark_slot2_draw && !eval.matched_override &&
      primary && primary->slot == 0 &&
      ContainsByte(primary->allowed_sheets, 0x92)) {
    primary = SpriteSlotRequirement{2, {0x92}};
    alt_slot.reset();
    eval.note = "Compiled Spark draw selects slot 2";
  }
  if (!primary.has_value() || primary->slot >= 4) {
    eval.status = SpriteLoadStatus::kUnmapped;
    eval.diagnostic_code = "SPR-GFX-002";
    return eval;
  }

  eval.expected_primary = primary;
  eval.expected_alt = alt_slot;
  eval.actual_primary_sheet = ctx.effective_sheets[primary->slot];

  if (ContainsByte(primary->allowed_sheets,
                   ctx.effective_sheets[primary->slot])) {
    eval.status = SpriteLoadStatus::kSatisfied;
    eval.matched_slot = static_cast<int>(primary->slot);
    return eval;
  }

  if (alt_slot.has_value() && alt_slot->slot < 4 &&
      ContainsByte(alt_slot->allowed_sheets,
                   ctx.effective_sheets[alt_slot->slot])) {
    eval.status = SpriteLoadStatus::kSatisfied;
    eval.matched_slot = static_cast<int>(alt_slot->slot);
    return eval;
  }

  eval.status = SpriteLoadStatus::kMissingSheet;
  eval.diagnostic_code = "SPR-GFX-001";
  return eval;
}

const SpriteDynamicVramInfo* ResolveEffectiveDynamicVram(
    const SpriteRequirementEntry* entry, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog) {
  if (entry == nullptr || catalog == nullptr) {
    return nullptr;
  }
  if (const auto* ov = FindOverride(*entry, ctx, *catalog)) {
    if (ov->dynamic_vram)
      return &*ov->dynamic_vram;
    if (ov->exempt || ov->unmapped || ov->primary)
      return nullptr;
  }
  if (entry->scope != SpriteRequirementScope::kBoth &&
      entry->scope != ctx.scope)
    return nullptr;
  return entry->dynamic_vram.has_value() ? &*entry->dynamic_vram : nullptr;
}

bool DynamicVramWritesSlot(const SpriteDynamicVramInfo& info, int slot) {
  if (slot < 0 || slot > 3) {
    return false;
  }
  const uint8_t target = static_cast<uint8_t>(slot);
  return ContainsByte(info.vram_slots, target) ||
         ContainsByte(info.full_slots, target);
}

bool SpriteUsesStaticSlot(const SpriteRequirementEntry* entry,
                          const SpriteLoadEvaluation& eval, int slot) {
  if (entry == nullptr ||
      (!eval.matched_override &&
       entry->kind != SpriteRequirementKind::kStaticSheet) ||
      slot < 0 || slot > 3) {
    return false;
  }
  if (eval.status == SpriteLoadStatus::kExemptPage0 ||
      eval.status == SpriteLoadStatus::kExemptDynamic ||
      eval.status == SpriteLoadStatus::kExemptOverride ||
      eval.status == SpriteLoadStatus::kUnmapped) {
    return false;
  }
  if (!eval.matched_override &&
      std::ranges::any_of(entry->specific_tiles, [slot](const auto& group) {
        return group.additional_read && slot == group.slot;
      }))
    return true;
  if (eval.matched_slot >= 0) {
    return eval.matched_slot == slot;
  }
  return (eval.expected_primary && eval.expected_primary->slot == slot) ||
         (eval.expected_alt && eval.expected_alt->slot == slot);
}

std::vector<DynamicVramSlotConflict> FindDynamicVramSlotConflicts(
    std::span<const uint8_t> sprite_ids, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog) {
  std::vector<SpriteActorRef> actors;
  actors.reserve(sprite_ids.size());
  for (uint8_t id : sprite_ids)
    actors.push_back({id, ctx.actor_subtype});
  return FindDynamicVramPlacementConflicts(actors, ctx, catalog);
}

std::vector<DynamicVramSlotConflict> FindDynamicVramPlacementConflicts(
    std::span<const SpriteActorRef> actors, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog) {
  std::vector<DynamicVramSlotConflict> conflicts;
  if (catalog == nullptr || !catalog->is_project_catalog()) {
    return conflicts;
  }
  std::vector<SpriteActorRef> unique_ids(actors.begin(), actors.end());
  std::sort(unique_ids.begin(), unique_ids.end());
  // Collapse actors selecting the same rule, while retaining both draw
  // paths if two subtypes of one id appear in the same room.
  std::set<std::pair<uint8_t, const SpriteRequirementOverride*>> seen;
  std::erase_if(unique_ids, [&](const SpriteActorRef& actor) {
    const auto* entry = catalog->Find(actor.id);
    auto location = ctx;
    location.actor_subtype = actor.subtype;
    const auto* rule =
        entry ? FindOverride(*entry, location, *catalog) : nullptr;
    return !seen.emplace(actor.id, rule).second;
  });

  std::vector<const SpriteRequirementEntry*> entries;
  std::vector<SpriteLoadEvaluation> evals;
  entries.reserve(unique_ids.size());
  evals.reserve(unique_ids.size());
  std::vector<SpriteLocationContext> placements;
  placements.reserve(unique_ids.size());
  for (const auto& [id, subtype] : unique_ids) {
    auto& location = placements.emplace_back(ctx);
    location.actor_subtype = subtype;
    entries.push_back(catalog->Find(id));
    evals.push_back(EvaluateSpriteLocationLoad(id, location, catalog));
  }

  for (size_t i = 0; i < unique_ids.size(); ++i) {
    const SpriteRequirementEntry* dyn_entry = entries[i];
    const SpriteDynamicVramInfo* dyn_info =
        ResolveEffectiveDynamicVram(dyn_entry, placements[i], catalog);
    if (dyn_info == nullptr) {
      continue;
    }
    for (int slot = 0; slot < 4; ++slot) {
      if (!DynamicVramWritesSlot(*dyn_info, slot)) {
        continue;
      }
      for (size_t j = 0; j < unique_ids.size(); ++j) {
        if (i == j || !SpriteUsesStaticSlot(entries[j], evals[j], slot)) {
          continue;
        }
        // A sparse upload and a fully described reader can share the same
        // slot. Retain the warning whenever either footprint is unknown.
        std::vector<uint8_t> overlap;
        const bool full = ContainsByte(dyn_info->full_slots, slot);
        if (!dyn_info->boss_dma && !full && evals[j].matched_slot >= 0) {
          const auto footprint = DescribeSpriteSheetFootprint(
              unique_ids[j].id, placements[j], *catalog);
          if (footprint.limitation.empty() && footprint.reads.any() &&
              footprint.load.ok()) {
            bool known = false;
            for (const auto tile : dyn_info->tiles) {
              if (tile / 64 != slot)
                continue;
              known = true;
              if (footprint.reads.test(tile))
                overlap.push_back(tile);
            }
            if (known && overlap.empty())
              continue;
          }
        }
        std::vector<uint8_t> allowed;
        if (evals[j].expected_primary &&
            evals[j].expected_primary->slot == slot) {
          allowed.insert(allowed.end(),
                         evals[j].expected_primary->allowed_sheets.begin(),
                         evals[j].expected_primary->allowed_sheets.end());
        }
        if (evals[j].expected_alt && evals[j].expected_alt->slot == slot) {
          allowed.insert(allowed.end(),
                         evals[j].expected_alt->allowed_sheets.begin(),
                         evals[j].expected_alt->allowed_sheets.end());
        }
        conflicts.push_back(DynamicVramSlotConflict{
            .dynamic_sprite_id = unique_ids[i].id,
            .dynamic_sprite_name = evals[i].resolved_name,
            .static_sprite_id = unique_ids[j].id,
            .static_sprite_name = evals[j].resolved_name,
            .slot = static_cast<uint8_t>(slot),
            .static_allowed_sheets = std::move(allowed),
            .overlapping_tiles = std::move(overlap),
            .full_slot = full,
        });
      }
    }
  }
  return conflicts;
}

std::optional<uint8_t> fortress::VerifiedPairSlot(
    const Rom& rom, int room, uint8_t group,
    const std::array<uint8_t, 4>& sheets, std::span<const uint8_t> placements) {
  const auto slot = PairSlot(rom, room, group, sheets, placements);
  if (!slot || !RoomSheetReader(rom).HasFortressGraphics())
    return std::nullopt;
  const auto layout = ReadAbyssLayout(rom);
  if (!layout)
    return std::nullopt;
  for (const auto& item : kResidents)
    if (std::ranges::contains(sheets, item.sheet) &&
        !MatchesBlock(rom, layout->Resolve(item.payload)))
      return std::nullopt;
  return slot;
}

static std::string ProjectInstructions(const std::filesystem::path& file) {
  std::istringstream source(ReadTextFileIfExists(file));
  std::string instructions;
  for (std::string line; std::getline(source, line);) {
    line.resize(std::min(line.size(), line.find(';')));
    const auto first = line.find_first_not_of(" \t\r");
    if (first != std::string::npos) {
      instructions +=
          line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
      instructions += '\n';
    }
  }
  return instructions;
}

bool ProjectDeclaresDirectC9Row(const std::filesystem::path& code_root) {
  if (code_root.empty())
    return false;
  const auto instructions =
      ProjectInstructions(code_root / "Sprites" / "NPCs" / "windmill_guy.asm");
  return instructions.find(
             "\norg $01B647\nJSL WindmillGuy_HeaderSpriteset\nNOP #5\n"
             "assert pc() == $01B650\npullpc\nWindmillGuy_HeaderSpriteset:\n"
             "{\nINY\nLDA.b [$0D], Y\nCMP.b #$22 : BNE .add_uw_offset\n"
             "LDA.b $A0 : CMP.b #$C9 : BNE .restore_header\n"
             "LDA.b $A1 : BNE .restore_header\nLDA.b #$22\nBRA .store\n"
             ".restore_header\nLDA.b #$22\n.add_uw_offset\nCLC : ADC.b #$40\n"
             ".store\nSTA.l $7E0AA3\nRTL\n}\n") != std::string::npos;
}

SpriteBuildAssignments ReadSpriteBuildAssignments(
    const std::filesystem::path& code_root) {
  if (code_root.empty())
    return {};
  const auto enemies = code_root / "Sprites" / "Enemies";
  static const std::regex slot_patch(
      R"((^|\n)\s*org\s+\$00DD04\s+db\s+\$3D\s+pullpc)", std::regex::icase);
  static const std::regex row_pair_patch(
      R"((^|\n)\s*org\s+\$00DD1F\s+db\s+\$3D,\s*\$0F,\s*\$22,\s*\$56\s+db\s+\$3D,\s*\$0F,\s*\$22,\s*\$52\s+assert)",
      std::regex::icase);
  const auto mushroom = ReadTextFileIfExists(code_root / "Sprites" / "Objects" /
                                             "stretch_mushroom.asm");
  using Rule = SpriteBuildAssignments::MushroomSheets;
  auto rule = Rule::kNone;
  if (mushroom.find("$00DB57,X : CMP.b #$8A : BEQ .first") != std::string::npos)
    rule = Rule::kLegacyFd;
  if (const auto lookup = mushroom.find("Mushroom_FindSheet:");
      lookup != std::string::npos &&
      mushroom.find("LDY.b #$86", lookup) != std::string::npos &&
      mushroom.find("LDY.b #$8A", lookup) != std::string::npos &&
      mushroom.find("CMP.l $00DB57,X", lookup) != std::string::npos)
    rule = Rule::kWorldSplit;
  SpriteBuildAssignments assignments{
      std::regex_search(ReadTextFileIfExists(enemies / "helmet_chuchu.asm"),
                        slot_patch),
      std::regex_search(ReadTextFileIfExists(enemies / "booki.asm"),
                        row_pair_patch),
      rule, ProjectDeclaresDirectC9Row(code_root)};
  const auto ow_quality = ProjectInstructions(code_root / "Overworld" /
                                              "special_overworld_quality.asm");
  // Match only the gate's own return, never a commented-out instruction or
  // an unrelated LDA #$09 later in the source.
  const auto gate = ow_quality.find(
      "SpecialOverworld_SkyGateSet:\n"
      "CMP.b #$10 : BNE SpecialOverworld_CheckSet\n");
  if (gate != std::string::npos &&
      ow_quality.find("CPX.b #$87 : BEQ SpecialOverworld_SkyGateSet\n") <
          gate) {
    const auto end = ow_quality.find("\nRTL\n", gate);
    if (end != std::string::npos) {
      const auto body = std::string_view(ow_quality).substr(gate, end - gate);
      assignments.sky_gate_swaps_87_to_09 =
          body.ends_with("\nLDA.b #$09") &&
          body.find(":\n", body.find('\n')) == std::string_view::npos;
    }
  }
  const auto flags =
      ReadTextFileIfExists(code_root / "Config/module_flags.asm");
  static const std::regex sprites_enabled(
      R"((^|\n)\s*!DISABLE_SPRITES\s*=\s*0\s*(;|\n|$))");
  if (!std::regex_search(flags, sprites_enabled))
    return assignments;
  // Read the four direct db rows. Reject expressions, truncated blocks and
  // unrelated org statements instead of guessing a compiled value.
  std::istringstream source(
      ReadTextFileIfExists(code_root / "Overworld/custom_gfx.asm"));
  std::string line;
  int next = -1;
  static const std::regex db(
      R"(^db\$([\da-f]{2}),\$([\da-f]{2}),\$([\da-f]{2}),\$([\da-f]{2})$)");
  while (std::getline(source, line)) {
    line = line.substr(0, line.find(';'));
    std::erase_if(line, [](unsigned char ch) { return std::isspace(ch); });
    if (line.empty())
      continue;
    std::transform(line.begin(), line.end(), line.begin(),
                   [](unsigned char ch) { return std::tolower(ch); });
    if (line == "org$00dc23" || line == "org$00dc27") {
      next = line == "org$00dc23" ? 0 : 1;
      continue;
    }
    if (next < 0)
      continue;
    std::smatch match;
    if (!std::regex_match(line, match, db)) {
      next = -1;
      continue;
    }
    std::array<uint8_t, 4> row{};
    for (int slot = 0; slot < 4; ++slot)
      row[slot] =
          static_cast<uint8_t>(std::stoi(match[slot + 1].str(), nullptr, 16));
    assignments.sea_rows[next] = row;
    next = (next == 0 || next == 3) ? -1 : next + 1;
  }
  return assignments;
}

std::optional<uint8_t> SpriteBuildAssignments::DuplicateMushroomSheet(
    const std::array<uint8_t, 4>& bytes, GfxSheetWindowWorld world) const {
  uint8_t raw = 0x8A;
  if (mushrooms == MushroomSheets::kNone)
    return std::nullopt;
  if (mushrooms == MushroomSheets::kWorldSplit) {
    if (world == GfxSheetWindowWorld::kDungeon)
      raw = 0x86;
    else if (world != GfxSheetWindowWorld::kLightWorld)
      return std::nullopt;
  }
  if (std::count(bytes.begin(), bytes.end(), raw) > 1)
    return static_cast<uint8_t>(kSpriteBlocksetGlobalSheetBase + raw);
  return std::nullopt;
}

std::optional<uint8_t> SpriteBuildAssignments::RawByte(int row,
                                                       int slot) const {
  if (row >= 0x33 && row <= 0x36 && slot >= 0 && slot < 4) {
    if (const auto& programmed = sea_rows[row - 0x33])
      return (*programmed)[slot];
  }
  if (assigns_6b_slot1 && row == 0x6B && slot == 1)
    return 0x3D;
  if (assigns_72_73 && (row == 0x72 || row == 0x73) && slot >= 0 && slot < 4) {
    const uint8_t bytes[] = {0x3D, 0x0F, 0x22, 0x56, 0x3D, 0x0F, 0x22, 0x52};
    return bytes[(row - 0x72) * 4 + slot];
  }
  return std::nullopt;
}

SpriteSheetFootprint DescribeSpriteSheetFootprint(
    uint8_t id, const SpriteLocationContext& context,
    const SpriteRequirementsCatalog& catalog) {
  SpriteSheetFootprint out;
  out.load = EvaluateSpriteLocationLoad(id, context, &catalog);
  const auto* entry = catalog.Find(id);
  if (!entry || (entry->scope != SpriteRequirementScope::kBoth &&
                 entry->scope != context.scope && !out.load.matched_override)) {
    out.load.status = SpriteLoadStatus::kUnmapped;
    out.limitation = "No rule for this scene";
    return out;
  }
  if (out.load.status == SpriteLoadStatus::kExemptDynamic) {
    out.limitation = "Upload extent unknown";
    const auto* dynamic = ResolveEffectiveDynamicVram(entry, context, &catalog);
    if (!dynamic)
      return out;
    const auto& dma = *dynamic;
    for (auto slot : dma.full_slots) {
      if (slot >= 4)
        continue;
      for (int i = 0; i < 64; ++i)
        out.writes.set(slot * 64 + i);
    }
    for (auto tile : dma.tiles)
      out.writes.set(tile);
    if (out.writes.any())
      out.limitation = "Known writes only. Other tiles unresolved";
    return out;
  }
  // A scene-only exemption (for example a Sky pipe) must never fall
  // back to the base actor's tile list or upload.
  if (out.load.matched_override && !out.load.expected_primary &&
      entry->kind != SpriteRequirementKind::kStaticSheet) {
    out.limitation =
        out.load.note.empty() ? "Scene-specific graphics" : out.load.note;
    return out;
  }
  const int slot = out.load.matched_slot;
  const auto& primary = out.load.expected_primary;
  const int mushroom_sheet = (id == 0x66 || id == 0xB1) && primary &&
                                     primary->allowed_sheets.size() == 1
                                 ? primary->allowed_sheets.front()
                                 : -1;
  const bool mushroom = mushroom_sheet == 0xFD ||
                        (mushroom_sheet == 0xF9 &&
                         context.scope == SpriteRequirementScope::kDungeon);
  if (mushroom && std::count(context.raw_sheets.begin(),
                             context.raw_sheets.end(), mushroom_sheet) > 1) {
    out.load.status = SpriteLoadStatus::kUnmapped;
    out.load.matched_slot = -1;
    out.limitation = absl::StrFormat(
        "Multiple $%02X slots. Drawing selects the first.", mushroom_sheet);
    return out;
  }
  const auto* matched_ov = out.load.matched_override
                               ? FindOverride(*entry, context, catalog)
                               : nullptr;
  const bool has_override_tiles =
      matched_ov != nullptr && !matched_ov->specific_tiles.empty();
  if ((out.load.matched_override || !out.load.note.empty()) &&
      !has_override_tiles &&
      !(mushroom && slot >= 0 && context.raw_sheets[slot] == mushroom_sheet &&
        context.effective_sheets[slot] == mushroom_sheet)) {
    out.limitation = out.load.note.empty() ? "Scene-specific tiles unresolved"
                                           : out.load.note;
    return out;
  }
  if (entry->kind == SpriteRequirementKind::kStaticSheet && slot < 0) {
    out.limitation = "No matching loaded slot for these tiles";
    return out;
  }
  if (out.load.status == SpriteLoadStatus::kExemptPage0) {
    out.limitation = "Fixed page rule. Special poses unresolved";
    return out;
  }
  const auto& specific_tiles =
      has_override_tiles ? matched_ov->specific_tiles : entry->specific_tiles;
  for (const auto& group : specific_tiles) {
    if (out.load.matched_slot >= 0 && group.slot != out.load.matched_slot &&
        (!group.additional_read ||
         (out.load.matched_override && !has_override_tiles)))
      continue;
    for (auto tile : group.tiles) {
      if (tile / 64 != group.slot) {
        out.reads.reset();
        out.limitation = "Catalog tile and slot disagree";
        return out;
      }
      out.reads.set(tile);
    }
  }
  if (out.reads.none())
    out.limitation = "Tile footprint unknown";
  return out;
}

SpriteGroupComparison CompareSpriteGroup(
    std::span<const uint8_t> actors, const SpriteLocationContext& context,
    const SpriteRequirementsCatalog& catalog,
    std::span<const SpritePoseReads> poses) {
  SpriteGroupComparison result;
  for (uint8_t id : actors) {
    auto& f = result.actors.emplace_back(
        DescribeSpriteSheetFootprint(id, context, catalog));
    for (const auto& pose : poses) {
      if (pose.actor != id)
        continue;
      // A drawing is evidence for reads only. Do not erase DMA claims or
      // certify a relocation when comparing an alternative row.
      f.reads = pose.tiles;
      if (!f.limitation.empty())
        f.limitation += ". ";
      f.limitation += "Snapshot reads use the captured OBJ indices";
      break;
    }
    result.incomplete |= !f.limitation.empty() || !f.load.ok();
    result.missing_sheet |= f.load.status == SpriteLoadStatus::kMissingSheet;
    result.overlaps |=
        (f.writes & (result.reads | result.writes)) | (f.reads & result.writes);
    result.reads |= f.reads;
    result.writes |= f.writes;
  }
  return result;
}

}  // namespace yaze::zelda3
