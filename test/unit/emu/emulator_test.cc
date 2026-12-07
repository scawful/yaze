#include "app/emu/emulator.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/music/music_editor.h"
#include "app/editor/music/music_player.h"
#include "app/emu/audio/audio_backend.h"
#include "app/emu/ui/debugger_ui.h"
#include "app/emu/ui/emulator_ui.h"
#include "app/emu/ui/input_handler.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/widgets/dungeon_object_emulator_preview.h"
#include "imgui/imgui.h"
#ifdef YAZE_ENABLE_GRPC
#include "app/emu/internal_emulator_adapter.h"
#endif
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/music/music_bank.h"

namespace yaze::emu {
namespace {

constexpr size_t kLoRomHeaderOffset = 0x7FC0;
constexpr size_t kTestRomSize = 512 * 1024;
constexpr int kNativeSampleRate = 32040;
constexpr double kNtscFrameRate = 60.0988;
constexpr double kPalFrameRate = 50.007;

std::vector<uint8_t> MakeTestRomData() {
  std::vector<uint8_t> rom_data(kTestRomSize, 0x00);
  rom_data[kLoRomHeaderOffset + 0x17] = 9;  // 0x400 << 9 = 512 KiB
  rom_data[kLoRomHeaderOffset + 0x18] = 3;  // Small SRAM allocation
  return rom_data;
}

TEST(EmulatorTest, ReloadRuntimeRomRecomputesTimingConstantsFromRegion) {
  const auto rom_data = MakeTestRomData();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_data).ok());

  Emulator emulator;
  emulator.snes().memory().set_pal_timing(false);
  ASSERT_TRUE(emulator.EnsureInitialized(&rom));

  EXPECT_NEAR(emulator.wanted_frames(),
              static_cast<float>(1.0 / kNtscFrameRate), 1e-6f);
  EXPECT_EQ(emulator.wanted_samples(),
            static_cast<int>(std::lround(kNativeSampleRate / kNtscFrameRate)));

  emulator.snes().memory().set_pal_timing(true);
  ASSERT_TRUE(emulator.ReloadRuntimeRom(rom.vector()).ok());

  EXPECT_NEAR(emulator.wanted_frames(), static_cast<float>(1.0 / kPalFrameRate),
              1e-6f);
  EXPECT_EQ(emulator.wanted_samples(),
            static_cast<int>(std::lround(kNativeSampleRate / kPalFrameRate)));
  EXPECT_TRUE(emulator.running());
}

class TextureCountingRenderer : public gfx::NullRenderer {
 public:
  gfx::TextureHandle CreateTextureWithFormat(int width, int height,
                                             uint32_t format,
                                             int access) override {
    ++created;
    return &texture;
  }

  int created = 0;
  int texture = 0;
};

TEST(EmulatorTest, RunCreatesPpuTextureAfterRuntimeReload) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());
  TextureCountingRenderer renderer;
  Emulator emulator;
  emulator.set_renderer(&renderer);

  // Run Project Output reloads the runtime before the viewer ever ran.
  ASSERT_TRUE(emulator.ReloadRuntimeRom(rom.vector()).ok());
  ASSERT_TRUE(emulator.is_snes_initialized());
  ASSERT_EQ(emulator.ppu_texture(), nullptr);

  emulator.Run(&rom);
  EXPECT_EQ(emulator.ppu_texture(), &renderer.texture)
      << "the viewer needs a texture without being opened before Run";
  EXPECT_EQ(renderer.created, 1);

  ASSERT_TRUE(emulator.ReloadRuntimeRom(rom.vector()).ok());
  emulator.Run(&rom);
  EXPECT_EQ(emulator.ppu_texture(), &renderer.texture);
  EXPECT_EQ(renderer.created, 1) << "a later reload reuses the texture";
}

TEST(EmulatorTest, RunAfterRuntimeReloadKeepsEmulatingWithoutATexture) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());
  gfx::NullRenderer renderer;
  Emulator emulator;
  emulator.set_renderer(&renderer);
  ASSERT_TRUE(emulator.ReloadRuntimeRom(rom.vector()).ok());

  emulator.Run(&rom);
  // Long enough for the next call to emulate and present a frame.
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  emulator.Run(&rom);

  EXPECT_EQ(emulator.ppu_texture(), nullptr);
  EXPECT_TRUE(emulator.running());
  EXPECT_GT(emulator.snes().mutable_cycles(), 0u)
      << "frames ran and skipped the missing texture";
}

TEST(EmulatorTest, NullRomAndStoppedSnesDoNotCrashOrHang) {
  Emulator emulator;
  // Uninitialized SNES before Init() must not OOB access_time on CpuRead.
  EXPECT_EQ(emulator.snes().CpuRead(0x01000000), 0x00);

  // Stopped SNES RunFrame / RunAudioFrame must return immediately.
  emulator.snes().RunFrame();
  emulator.snes().RunAudioFrame();

  // Null renderer + null ROM must not dereference null ROM pointer.
  emulator.Run(nullptr);
  gfx::NullRenderer renderer;
  emulator.set_renderer(&renderer);
  emulator.Run(nullptr);

  // Breakpoint pausing inside RunFrame must return cleanly without hanging.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());
  ASSERT_TRUE(emulator.EnsureInitialized(&rom));
  emulator.snes().cpu().on_breakpoint_hit_ = [](uint32_t) {
    return true;
  };
  emulator.snes().RunFrame();
  EXPECT_EQ(emulator.snes().mutable_cycles(), 0u);
}

TEST(EmulatorTest, SpcOnlyAudioFrameAdvancesApuWithoutRunning65816Cpu) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());

  audio::NullAudioBackend null_audio;
  audio::AudioConfig cfg;
  cfg.sample_rate = 48000;
  cfg.channels = 2;
  cfg.buffer_frames = 1024;
  ASSERT_TRUE(null_audio.Initialize(cfg));
  null_audio.SetAudioStreamResampling(true, 32040, 2);

  Emulator emulator;
  emulator.SetExternalAudioBackend(&null_audio);
  ASSERT_TRUE(emulator.EnsureInitialized(&rom));
  emulator.set_running(true);
  emulator.set_spc_only_audio_mode(true);

  const uint16_t pc_before = emulator.snes().cpu().PC;
  const uint8_t pb_before = emulator.snes().cpu().PB;
  const uint64_t apu_before = emulator.snes().apu().GetCycles();

  emulator.RunAudioFrame();

  EXPECT_EQ(emulator.snes().cpu().PC, pc_before);
  EXPECT_EQ(emulator.snes().cpu().PB, pb_before);
  EXPECT_GT(emulator.snes().apu().GetCycles(), apu_before);
  EXPECT_GT(null_audio.GetTotalQueuedFrames(), 0u);
  EXPECT_GT(emulator.GetMetrics().audio_frames_queued, 0u);
}

#ifdef YAZE_ENABLE_GRPC
TEST(EmulatorTest, InternalEmulatorAdapterGuardsUninitializedState) {
  Emulator emulator;
  InternalEmulatorAdapter adapter(&emulator);
  EXPECT_TRUE(adapter.IsConnected());
  EXPECT_FALSE(adapter.IsRunning());

  EXPECT_FALSE(adapter.Step(1).ok());
  EXPECT_FALSE(adapter.ReadByte(0x7E0000).ok());
  EXPECT_FALSE(adapter.WriteByte(0x7E0000, 0x42).ok());
  CpuStateSnapshot snap{};
  EXPECT_FALSE(adapter.GetCpuState(&snap).ok());
  EXPECT_FALSE(adapter.GetCpuState(nullptr).ok());

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());
  ASSERT_TRUE(emulator.EnsureInitialized(&rom));
  EXPECT_TRUE(adapter.Step(0).ok());
  EXPECT_FALSE(adapter.GetCpuState(nullptr).ok());
  EXPECT_TRUE(adapter.GetCpuState(&snap).ok());
}
#endif

TEST(EmulatorTest, MusicPlayerGuardsNullBankAndChannelBounds) {
  zelda3::music::MusicBank bank;
  editor::music::MusicPlayer empty_player(nullptr);
  EXPECT_FALSE(empty_player.IsAudioReady());
  empty_player.PlaySong(0);
  empty_player.PreviewInstrument(0);
  empty_player.PreviewSample(0);
  empty_player.SeekToSegment(-1);

  zelda3::music::MusicSegment segment;
  EXPECT_EQ(empty_player.ResolveInstrumentForEvent(segment, -1, 0), nullptr);
  EXPECT_EQ(empty_player.ResolveInstrumentForEvent(segment, 8, 0), nullptr);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(MakeTestRomData()).ok());
  yaze::editor::MusicEditor music_editor(&rom);
  EXPECT_EQ(music_editor.rom(), &rom);

  // SetRom forwards to MusicPlayer once initialized, and Initialize sets up
  // view callbacks even without a WorkspaceWindowManager.
  music_editor.Initialize();
  music_editor.set_rom(nullptr);
  EXPECT_EQ(music_editor.rom(), nullptr);
  music_editor.set_rom(&rom);
  EXPECT_EQ(music_editor.rom(), &rom);

  yaze::editor::music::MusicPlayer player(&bank);
  EXPECT_FALSE(player.IsAudioReady());
  player.SetRom(&rom);
  EXPECT_TRUE(player.IsAudioReady());

  zelda3::music::MusicSong song;
  song.name = "Test";
  song.segments.resize(1);
  zelda3::music::TrackEvent note_evt;
  note_evt.type = zelda3::music::TrackEvent::Type::Note;
  note_evt.note.pitch = 0x80 + 36;
  // Out-of-range channels must safely ignore note previews.
  player.PreviewNote(song, note_evt, 0, -1);
  player.PreviewNote(song, note_evt, 0, 8);
}

TEST(EmulatorTest, DungeonObjectEmulatorPreviewReturnTrapExitsWithoutTimeout) {
  // Synthetic LoROM with a Type-1 object 0 drawing handler at $01:9000 = RTL
  // and minimal empty GameData palette so TriggerEmulatedRender reaches the CPU loop.
  auto rom_data = MakeTestRomData();
  rom_data[0x8000] = 0x00;  // data offset lo
  rom_data[0x8001] = 0x00;  // data offset hi
  rom_data[0x8200] = 0x00;  // handler $9000 lo
  rom_data[0x8201] = 0x90;  // handler $9000 hi
  rom_data[0x9000] = 0x6B;  // RTL opcode at $01:9000

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_data).ok());
  gfx::NullRenderer renderer;
  auto game_data = std::make_unique<zelda3::GameData>(&rom);
  gfx::SnesPalette pal;
  for (int i = 0; i < 90; ++i) {
    pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(0)));
  }
  game_data->palette_groups.dungeon_main.AddPalette(pal);

  gui::DungeonObjectEmulatorPreview preview;
  preview.Initialize(&renderer, &rom, game_data.get());
  preview.TriggerEmulatedRender();

  EXPECT_TRUE(preview.last_error().empty()) << preview.last_error();
  EXPECT_GT(preview.last_cycle_count(), 0);
  EXPECT_LT(preview.last_cycle_count(), 100)
      << "RTL to $01:FF00 trap must exit immediately without hitting 100k "
         "timeout";

  // Re-initializing preview must invalidate cached state cleanly.
  preview.Initialize(&renderer, &rom, nullptr);
  EXPECT_TRUE(preview.static_render_dirty());
}

TEST(EmulatorTest, PpuOutOfBoundsScanlinesDoNotCorruptMemory) {
  auto snes = std::make_unique<Snes>();
  snes->Init(MakeTestRomData());
  auto& ppu = snes->ppu();
  ppu.HandleFrameStart();
  ASSERT_TRUE(ppu.even_frame);

  // Scanline 0 previously wrote row = -1 before pixelBuffer, corrupting bg_layers_.
  ppu.RunLine(0);
  ppu.RunLine(240);
  ppu.HandlePixel(-1, 1);
  ppu.HandlePixel(256, 1);
  ppu.RunLine(1);
  ppu.HandleVblank();

  // Destruction exercises BackgroundLayer::~BackgroundLayer() integrity.
  snes.reset();
}

TEST(EmulatorUiTest, ShortcutsGateOnTextInputAndPopups) {
  EXPECT_TRUE(ui::ShouldHandleEmulatorShortcuts(/*want_text_input=*/false,
                                                /*any_popup_open=*/false));
  EXPECT_FALSE(ui::ShouldHandleEmulatorShortcuts(/*want_text_input=*/true,
                                                 /*any_popup_open=*/false));
  EXPECT_FALSE(ui::ShouldHandleEmulatorShortcuts(/*want_text_input=*/false,
                                                 /*any_popup_open=*/true));
  EXPECT_FALSE(ui::ShouldHandleEmulatorShortcuts(/*want_text_input=*/true,
                                                 /*any_popup_open=*/true));
}

TEST(EmulatorUiTest, TabHoldTurboPreservesManualCheckboxState) {
  ui::TurboHoldState state;

  // Manual turbo off -> Tab hold turns turbo on, release restores off.
  EXPECT_FALSE(ui::ComputeTurboModeForTabHold(false, true, false, &state));
  EXPECT_TRUE(ui::ComputeTurboModeForTabHold(true, true, false, &state));
  EXPECT_TRUE(state.tab_held_active);
  EXPECT_FALSE(ui::ComputeTurboModeForTabHold(false, true, true, &state));
  EXPECT_FALSE(state.tab_held_active);

  // Manual turbo on -> idle frames do not overwrite it to false; Tab hold
  // keeps it on and release restores it to on.
  EXPECT_TRUE(ui::ComputeTurboModeForTabHold(false, true, true, &state));
  EXPECT_TRUE(ui::ComputeTurboModeForTabHold(true, true, true, &state));
  EXPECT_TRUE(ui::ComputeTurboModeForTabHold(false, true, true, &state));

  // If text input takes focus while Tab is held, temporary turbo releases.
  EXPECT_TRUE(ui::ComputeTurboModeForTabHold(true, true, false, &state));
  EXPECT_FALSE(ui::ComputeTurboModeForTabHold(true, false, true, &state));
  EXPECT_FALSE(state.tab_held_active);
}

TEST(EmulatorUiTest, ParseBreakpointAddressValidates24BitHexFormats) {
  EXPECT_EQ(ui::ParseBreakpointAddress("00FFD9"), 0x00FFD9u);
  EXPECT_EQ(ui::ParseBreakpointAddress("$7E0010"), 0x7E0010u);
  EXPECT_EQ(ui::ParseBreakpointAddress("  0x808000 "), 0x808000u);
  EXPECT_EQ(ui::ParseBreakpointAddress("0"), 0x000000u);
  EXPECT_EQ(ui::ParseBreakpointAddress("$FFFFFF"), 0xFFFFFFu);

  EXPECT_EQ(ui::ParseBreakpointAddress(""), std::nullopt);
  EXPECT_EQ(ui::ParseBreakpointAddress("   "), std::nullopt);
  EXPECT_EQ(ui::ParseBreakpointAddress("$"), std::nullopt);
  EXPECT_EQ(ui::ParseBreakpointAddress("0x"), std::nullopt);
  EXPECT_EQ(ui::ParseBreakpointAddress("ZZZZ"), std::nullopt);
  EXPECT_EQ(ui::ParseBreakpointAddress("1000000"), std::nullopt);
}

TEST(EmulatorUiTest, RenderPanelsSmokeWithLiveBreakpointManager) {
  ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  Emulator emulator;
  const uint32_t bp_id = emulator.breakpoint_manager().AddBreakpoint(
      0x00FFD9, BreakpointManager::Type::EXECUTE,
      BreakpointManager::CpuType::CPU_65816, "", "Test BP");
  ASSERT_EQ(emulator.breakpoint_manager().GetAllBreakpoints().size(), 1u);

  ImGui::NewFrame();
  if (ImGui::Begin("EmuUiSmoke")) {
    ui::RenderNavBar(&emulator);
    ui::RenderBreakpointList(&emulator);
    ui::RenderModernCpuDebugger(&emulator);
    ui::RenderSaveStates(&emulator);
  }
  ImGui::End();
  bool show_shortcuts = true;
  ui::RenderKeyboardShortcuts(&show_shortcuts);
  EXPECT_TRUE(show_shortcuts);
  ImGui::EndFrame();

  emulator.breakpoint_manager().RemoveBreakpoint(bp_id);
  EXPECT_TRUE(emulator.breakpoint_manager().GetAllBreakpoints().empty());

  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

}  // namespace
}  // namespace yaze::emu
