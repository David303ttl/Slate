/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"

namespace {
SLATE_TEST(panel_bank_name_shows_and_renames) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    const auto shows = [&](uint8_t row, const char* text) { return panel.shows(row, text); };
    panel.open("Program");
    f.await([&] { return shows(3, "E3:Mode E4:ALL"); });
    panel.turn(2, 1);
    panel.turn(2, 1);
    f.await([&] { return shows(0, "BANK NAME") && shows(2, "(unnamed)"); });
    assert(shows(1, "P000 B000") && shows(3, "PUSH Rename  E3:Mode"));
    panel.turn(1, 1);
    panel.turn(3, 1);
    assert(shows(1, "P000 B000"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(shows(0, "E1:Pos E2:Char  BANK") && shows(3, "E2:Enter first char"));
    panel.turn(1, 1);
    panel.turn(3, 1);
    assert(shows(0, "E1:Pos E2:Char  BANK") && shows(1, "A") && shows(3, "E3:Del/Ins"));
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return shows(3, "Saved        E3:Mode"); });
    assert(shows(2, "A"));
    panel.turn(2, -1);
    panel.turn(2, -1);
    f.await([&] { return shows(3, "A"); });
    panel.turn(0, 1);
    f.await([&] { return shows(3, "E3:Mode E4:ALL") && shows(1, "P000 B001 S001"); });
    panel.turn(0, -1);
    f.await([&] { return shows(3, "A") && shows(2, "Empty slot"); });
    panel.turn(2, 1);
    panel.turn(2, 1);
    f.disk.media.state = MediaState::absent;
    ++f.disk.media.epoch;
    f.await([&] { return shows(0, "BANK NAME") && !shows(3, "PUSH Rename  E3:Mode"); });
    panel.press(SLATE_CONTROL_PUSH);
    assert(shows(0, "BANK NAME"));
}

SLATE_TEST(panel_slot_three_recall) {
    LivePresetFixture f;
    auto& panel=ApplicationRuntimeTestAccess::panel(f.app);
    constexpr auto level=SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    const float original=f.sound(0,level), companion=f.sound(1,level);
    preset::Candidate program{};
    assert(preset::initialize_candidate(program,Kind::program));
    program.name={"Slot Three", 1};
    const auto* layout=generated_parameter_layout_for_engine(program.sounds[0].engine);
    for(uint16_t i=0;i<layout->count;++i)
        if(layout->parameters[i]==&slate_parameters[level]) program.sounds[0].values[i].continuous=-9;
    f.disk.install(Kind::program, 3, encode_fixture(program, Kind::program, 3), true);
    f.setting(0, SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE, 1);
    f.disk.install(Kind::program,5,{},true);
    f.disk.install(Kind::program,6,{},true);
    auto press=[&](uint8_t control){ panel.accept({0,SLATE_PANEL_BUTTON_EDGE,control,SLATE_PANEL_PRESSED,0},f.synthesis,{},
                                                   ApplicationRuntimeTestAccess::panel_config(f.app)); };
    auto turn=[&](uint8_t control,int8_t steps){ panel.accept({0,SLATE_PANEL_ENCODER_DELTA,control,steps,0},f.synthesis,{},
                                                              ApplicationRuntimeTestAccess::panel_config(f.app)); };
    const auto address=[&](uint8_t timbre,uint8_t slot){
        return ApplicationRuntimeTestAccess::program_address(f.app,timbre)==preset::CatalogAddress{0,slot};
    };
    auto shows=[&](unsigned row,const char* value){
        ApplicationStatus display{};
        panel.render(display,f.synthesis,ApplicationRuntimeTestAccess::panel_config(f.app));
        return !std::memcmp(display.cells+row*SLATE_DISPLAY_COLUMNS,value,std::strlen(value));
    };
    uint32_t spin_us=0;
    press(SLATE_CONTROL_MENU);turn(0, 3);press(SLATE_CONTROL_PUSH);
    assert(panel.browsing_presets());
    f.step();
    // Slots browse faster on a quick spin and one at a time on slow detents.
    const auto spin=[&](int8_t direction,uint32_t interval_us){
        spin_us+=interval_us;
        panel.accept({spin_us,SLATE_PANEL_ENCODER_DELTA,1,direction,SLATE_PANEL_PHYSICAL_DETENT},f.synthesis,{},
                     ApplicationRuntimeTestAccess::panel_config(f.app));
    };
    spin(1,0);spin(1,20'000);assert(panel.highlighted().slot==7);
    spin(-1,20'000);spin(-1,120'000);spin(-1,120'000);spin(-1,120'000);spin(-1,120'000);spin(-1,120'000);
    assert(panel.highlighted().slot==1);
    turn(1,2);
    press(SLATE_CONTROL_PUSH);
    assert(panel.preset_request()==PresetRequest::preview);
    f.await([&]{return shows(2,"Slot Three");});
    assert(shows(0,"PROGRAM A SUB") && shows(3,"E3:Mode"));
    assert(shows(1,"P000 B000 S003 BASS"));
    turn(1,-2);
    turn(3,1);
    f.await([&]{return shows(3,"E3:Mode E4:BASS") && shows(2,"Slot Three");});
    assert(shows(1,"P000 B000 S003 BASS"));
    turn(3,-1);
    f.await([&]{return shows(3,"E3:Mode E4:ALL");});
    assert(f.sound(0,level)==original && f.sound(1,level)==companion);
    f.edit(0,level,-12);
    press(SLATE_CONTROL_PUSH);f.step();
    assert(shows(3,"PUSH discard edits") && f.sound(0,level)==-12);
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::loaded);
    assert(shows(3,"Loaded") && address(0,3) && f.sound(0,level)==-9 && f.sound(1,level)==companion);
    assert(f.synthesis.timbre_muted(0) && !f.synthesis.timbre_muted(1));
    turn(1,-1);f.await([&]{return shows(2,"Empty slot");});
    assert(shows(0,"PROGRAM A           ") && shows(3,"E3:Mode E4:ALL"));
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::missing);
    assert(f.sound(0,level)==-9 && address(0,3));

    slate_parameter_value acid{};
    acid.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID;
    assert(select_engine(f.synthesis, 1,acid,true)==ControlStageStatus::staged);
    render_application_audio(f.app);
    f.start_save(Kind::program,1,4);
    f.run(FatStatus::saved);
    assert(address(1,4));
    press(SLATE_CONTROL_TIMBRE);turn(1,-1);
    f.await([&]{return shows(0,"PROGRAM B ACID > SUB") && shows(2,"Slot Three");});
    assert(f.synthesis.bound_engine(1)==EngineId::acid && shows(3,"E3:Mode"));
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::loaded);
    assert(shows(0,"PROGRAM B SUB") && shows(3,"Loaded"));
    assert(f.synthesis.bound_engine(1)==EngineId::subtractive && f.sound(0,level)==-9);
    turn(1,1);
    f.await([&]{return shows(0,"PROGRAM B SUB > ACID");});
    assert(f.synthesis.bound_engine(1)==EngineId::subtractive);

    turn(2,1);
    f.await([&]{return shows(3,"PUSH Save");});
    const auto writes = f.disk.writes;
    press(SLATE_CONTROL_PUSH);f.step();
    f.await([&]{return shows(3,"PUSH Overwrite");});
    assert(f.disk.writes==writes);
    turn(1,1);
    f.await([&]{return shows(2,"Empty slot") && shows(3,"PUSH Save");});
    turn(3,1);f.step();
    assert(shows(1,"Slot Three") && shows(2,"^"));
    assert(shows(0,"E1:Pos E2:Char  BASS"));
    turn(3,1);
    assert(shows(0,"E1:Pos E2:Char  ACID"));
    assert(f.app.musical_preset_dirty(Kind::program, 1));
    turn(1,1);
    press(SLATE_CONTROL_MENU);f.await([&]{return shows(3,"PUSH Save");});
    assert(f.disk.writes==writes);
    turn(3,1);f.step();
    assert(shows(1,"Slot Three") && shows(0,"E1:Pos E2:Char  BASS"));
    turn(2,-20);
    assert(shows(3,"E2:Enter first char"));
    press(SLATE_CONTROL_PUSH);f.step();
    assert(f.disk.writes==writes);
    turn(1,1);turn(0,1);turn(1,2);
    assert(shows(1,"AB"));
    turn(2,1);
    assert(shows(1,"A B"));
    turn(1,'C'-' ');
    turn(0,1);turn(2,-1);
    assert(shows(1,"AC "));
    f.edit(1,level,-7);
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::saved);
    assert(f.disk.writes>writes && shows(2,"AC ") && shows(3,"Saved"));
    assert(address(1,5) && !f.app.musical_preset_dirty(Kind::program,1));
    turn(1,-1);
    f.await([&]{return shows(3,"PUSH Save");});
    turn(3,1);f.step();
    assert(shows(1,"AC "));
    turn(0,1);turn(1,1);
    press(SLATE_CONTROL_PUSH);f.step();f.await([&]{return shows(3,"PUSH Overwrite");});
    assert(!shows(2,"AD "));
    f.edit(1,level,-8);
    press(SLATE_CONTROL_PUSH);f.step();f.await([&]{return shows(3,"PUSH Overwrite");});
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::saved);
    assert(shows(2,"AD ") && shows(3,"Saved") && address(1,4));
    turn(2,-1);turn(1,1);
    f.await([&]{return shows(3,"E3:Mode");});
    press(SLATE_CONTROL_PUSH);f.step();f.run(FatStatus::loaded);
    assert(shows(2,"AC ") && f.sound(1,level)==-7 && f.sound(0,level)==-9);
    turn(2,1);turn(1,1);
    f.await([&]{return shows(2,"Empty slot") && shows(3,"PUSH Save");});
    const auto before_cancel=f.disk.writes;
    press(SLATE_CONTROL_PUSH);
    f.await([&]{return ApplicationRuntimeTestAccess::writing_preset(f.app);});
    press(SLATE_CONTROL_MENU);
    f.run(FatStatus::ready);
    assert(f.disk.writes==before_cancel);
}

SLATE_TEST(panel_config_persists_midi_controls) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    const auto read = [](ApplicationRuntime& app, uint32_t parameter, uint8_t target = 0) {
        slate_parameter_value value{};
        assert(app.read_config_setting(target, parameter, value));
        return value.discrete;
    };
    f.disk.install(Kind::config, preset::config_slot, {}, true);
    panel.open_setup("MIDI");
    assert(panel.shows(0, "MIDI A RECEIVE") && panel.shows(1, " CHAN  CLK   PC  PAT"));
    panel.turn(2, -1);
    assert(panel.shows(2, "    1  INT  OFF  OFF"));
    panel.press(SLATE_CONTROL_TIMBRE);
    assert(panel.shows(0, "MIDI B RECEIVE     *") && panel.shows(2, "    2  INT   ON  OFF"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(2, "  ALL  ALL  ALL  ALL"));
    panel.turn(0, -1);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI FILTERS DIN RX*") && panel.shows(2, " DINR  ALL   ON"));
    panel.turn(2, -1);
    assert(panel.shows(2, " DINR  ALL  OFF"));
    panel.turn(1, 1);
    assert(panel.shows(3, "Notes"));
    panel.turn(2, 1);
    panel.turn(1, -1);
    assert(panel.shows(2, " DINR  ALL  MIX"));
    panel.turn(0, 1);
    assert(panel.shows(0, "MIDI FILTERS DIN TX*") && panel.shows(2, " DINT  ALL   ON"));
    panel.turn(2, -1);
    panel.turn(0, 1);
    assert(panel.shows(0, "MIDI FILTERS USB RX*") && panel.shows(2, " USBR  ALL   ON"));
    panel.turn(2, -1);
    panel.turn(0, 1);
    assert(panel.shows(0, "MIDI FILTERS USB TX*") && panel.shows(2, " USBT  ALL   ON"));
    panel.turn(2, -1);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI THRU          *") && panel.shows(3, "IN     PUSH CC SRC"));
    panel.turn(0, 1);
    panel.turn(1, 2);
    assert(panel.shows(2, "  DIN  USB   ON   ON"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI CC SRC        *") && panel.shows(3, "MOD SRC PUSH RECEIVE"));
    slate_parameter_value assigned{};
    panel.turn(0, 5);
    panel.turn(3, -3);
    assert(f.app.read_config_setting(0, SLATE_PARAMETER_MIDI_SOURCE_CC_A, assigned) &&
           assigned.discrete == SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP + 5);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI OUT           *") && panel.shows(2, "  OFF"));
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI B RECEIVE     *"));
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "MIDI THRU          *"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "MIDI FILTERS USB TX*"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(2, "  OFF NONE NONE NONE"));
    panel.turn(0, 1);
    assert(panel.shows(2, "  MIX NONE NONE NONE"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "SETUP              *") && panel.shows(1, "MIDI") && panel.shows(2, "Unsaved changes"));
    panel.turn(0, -2);
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(0, "GENERAL*       START") && panel.shows(1, "INIT       SAVR MODE") &&
           panel.shows(3, "PUSH Save Config"));
    assert(panel.shows(2, "             2M  MIX"));
    panel.turn(2, -2);
    assert(panel.shows(2, "            OFF  MIX"));
    panel.turn(3, 1);
    assert(panel.shows(2, "            OFFSPLIT"));
    fake.usb_audio_mode.enabled = 1;
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);
    assert(panel.shows(0, "GENERAL        START") && panel.shows(3, "Saved"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "SETUP") && panel.shows(2, "Saved"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "TOOLS") && panel.shows(1, "Setup"));

    SynthesisRuntime restarted{};
    TestApplication app{restarted};
    fake.usb_audio_mode.enabled = 0;
    cold_boot(app, f.disk);
    assert(fake.usb_audio_mode.enabled);
    assert(read(app, SLATE_PARAMETER_SYSTEM_SCREENSAVER) == 0);
    assert(read(app, SLATE_PARAMETER_OUTPUT_MODE, 0) == SLATE_PARAMETER_OUTPUT_MODE_SPLIT);
    assert(read(app, SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE, 0) == 0);
    assert(read(app, SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE, 1) == 1);
    assert(read(app, SLATE_PARAMETER_MIDI_DIN_RX) == 1 &&
           read(app, SLATE_PARAMETER_MIDI_DIN_RX_GROUPS) == midi_group_bit(MidiGroup::notes));
    assert(read(app, SLATE_PARAMETER_MIDI_USB_RX) == 1 && read(app, SLATE_PARAMETER_MIDI_USB_RX_GROUPS) == 0);
    assert(read(app, SLATE_PARAMETER_MIDI_DIN_TX_GROUPS) == 0 &&
           read(app, SLATE_PARAMETER_MIDI_USB_TX_GROUPS) == 0);
    assert(read(app, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE) == SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_DIN &&
           read(app, SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE) == SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_USB);
    assert(read(app, SLATE_PARAMETER_MIDI_SOURCE_CC_A) == SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP + 5 &&
           read(app, SLATE_PARAMETER_MIDI_SOURCE_CC_B) == SLATE_PARAMETER_MIDI_SOURCE_CC_B_DEFAULT_STARTUP &&
           read(app, SLATE_PARAMETER_MIDI_SOURCE_CC_D) == SLATE_PARAMETER_MIDI_SOURCE_CC_D_DEFAULT_STARTUP - 3);
}

SLATE_TEST(panel_setup_tracks_unsaved_config) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    const auto out_channel = [&](int32_t channel) {
        slate_parameter_value value{};
        value.discrete = channel;
        assert(f.app.set_config_setting(0, SLATE_PARAMETER_MIDI_OUT_CHANNEL, value, fake.current_time_us));
    };
    f.disk.install(Kind::config, preset::config_slot, {}, true);
    panel.open("Setup");
    assert(panel.shows(0, "SETUP") && panel.shows(2, "Saved"));
    out_channel(3);
    assert(panel.shows(0, "SETUP              *") && panel.shows(2, "Unsaved changes"));
    panel.choose("Save Config");
    f.step();
    f.run(FatStatus::saved);
    assert(panel.shows(0, "GENERAL        START") && panel.shows(3, "Saved"));

    panel.press(SLATE_CONTROL_MENU);
    out_channel(4);
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "SAVE CONFIG?") && panel.shows(2, "") && panel.shows(3, "PUSH Save  BACK Keep"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "TOOLS") && panel.shows(1, "Setup"));

    panel.press(SLATE_CONTROL_PUSH);
    panel.press(SLATE_CONTROL_SOUND);
    assert(panel.shows(0, "SAVE CONFIG?"));
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::confirmation);
    assert(panel.shows(3, "PUSH Overwrite"));
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);
    assert(panel.shows(3, "Saved"));
    panel.press(SLATE_CONTROL_SOUND);
    assert(!panel.shows(0, "SAVE CONFIG?") && !panel.shows(0, "GENERAL        START"));

    SynthesisRuntime restarted{};
    TestApplication app{restarted};
    cold_boot(app, f.disk);
    slate_parameter_value out{};
    assert(app.read_config_setting(0, SLATE_PARAMETER_MIDI_OUT_CHANNEL, out) && out.discrete == 4);
}

SLATE_TEST(panel_config_save_cancelled_mid_capture_restarts_capture) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    const auto din_rx = [&](int32_t enabled) {
        slate_parameter_value value{};
        value.discrete = enabled;
        assert(f.app.set_config_setting(0, SLATE_PARAMETER_MIDI_DIN_RX, value, fake.current_time_us));
    };
    f.disk.install(Kind::config, preset::config_slot, {}, true);
    din_rx(0);
    panel.open_setup("General");
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return ApplicationRuntimeTestAccess::config_transfer_pending(f.app); });
    panel.press(SLATE_CONTROL_MENU);
    f.step();
    assert(!ApplicationRuntimeTestAccess::config_transfer_pending(f.app));
    din_rx(1);
    panel.choose("Save Config");
    f.step();
    f.run(FatStatus::saved);

    SynthesisRuntime restarted{};
    TestApplication app{restarted};
    cold_boot(app, f.disk);
    slate_parameter_value din{};
    assert(app.read_config_setting(0, SLATE_PARAMETER_MIDI_DIN_RX, din) && din.discrete == 1);
}

SLATE_TEST(panel_performance_saves_recalls_and_starts_after_boot) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    const LinearPhrase phrase{{{LinearStepKind::note, 0, 100}}, 1};
    f.edit(0, level, -7);
    f.edit(1, level, -15);
    constexpr auto mute = SLATE_PARAMETER_OUTPUT_TIMBRE_MUTE;
    f.setting(1, mute, 1);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        f.setting(timbre, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
        f.setting(timbre, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 63 + timbre);
        assert(slate::KernelStateProbe::handoff(f.synthesis).replace_linear_phrase(timbre, phrase));
    }
    panel.open("Projects");
    assert(panel.shows(0, "PROJECT LOAD"));
    panel.turn(1, 1);
    panel.turn(2, 1);
    f.await([&] { return panel.shows(3, "PUSH Save"); });
    assert(panel.shows(0, "PROJECT SAVE") && panel.shows(1, "Project P001") && panel.shows(2, "Empty slot"));
    panel.press(SLATE_CONTROL_PUSH);
    const auto first_save = f.disk.writes;
    f.await([&] { return f.disk.writes > first_save; });
    f.disk.wait = true;
    panel.press(SLATE_CONTROL_PUSH);
    assert(panel.shows(3, "BUSY Saving"));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(0, "TOOLS") && panel.shows(2, "BUSY"));
    f.step();
    assert(f.app.musical_preset_status() == FatStatus::pending);
    f.disk.wait = false;
    f.run(FatStatus::saved);
    panel.press(SLATE_CONTROL_PUSH);
    panel.turn(1, 1);
    f.await([&] { return panel.shows(2, "SLOT READY"); });
    panel.turn(2, 1);
    f.await([&] { return panel.shows(3, "PUSH Save"); });
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return panel.shows(3, "PUSH Overwrite"); });
    const auto before_overwrite = f.disk.writes;
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(3, "PUSH Save") && f.disk.writes == before_overwrite);
    panel.turn(2, -1);
    f.await([&] { return panel.shows(3, "PUSH Load    E3:Mode"); });
    f.setting(1, mute, 0);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, "PUSH discard edits"));
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::loaded);
    assert(panel.shows(3, "Loaded       E3:Mode") && f.sound(0, level) == -7 && f.sound(1, level) == -15);
    assert(!f.synthesis.timbre_muted(0) && f.synthesis.timbre_muted(1));

    f.disk.install(Kind::config, preset::config_slot, {}, true);
    panel.open_setup("General");
    panel.turn(1, 2);
    assert(panel.shows(1, "P001       SAVR MODE"));
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);

    SynthesisRuntime restarted{};
    TestApplication app{restarted};
    cold_boot(app, f.disk);
    slate_parameter_value saver{};
    assert(app.read_config_setting(0, SLATE_PARAMETER_SYSTEM_SCREENSAVER, saver) && saver.discrete == SLATE_PARAMETER_SYSTEM_SCREENSAVER_DEFAULT_STARTUP);
    auto& handoff = slate::KernelStateProbe::handoff(restarted);
    assert(!handoff.transport().running());
    assert(!handoff.timbre_muted(0) && handoff.timbre_muted(1));
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        assert(handoff.sequencer().committed_phrase(timbre)->steps[0] == phrase.steps[0]);
        slate_parameter_value root{};
        assert(handoff.sequencer().read_setting(timbre, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, root) &&
               root.discrete == 63 + timbre);
    }
    PresetPanel restarted_panel{app};
    restarted_panel.press(SLATE_CONTROL_SOUND);
    restarted_panel.press(SLATE_CONTROL_SEQ);
    restarted_panel.press(SLATE_CONTROL_SEQ);
    assert(restarted_panel.shows(0, "A SEQ TRANSP    2/10"));
    restarted_panel.press(SLATE_CONTROL_PUSH);
    render_application_audio(app);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        assert(handoff.gate_open(timbre) && handoff.sequencer().position(timbre) == 1);
}

SLATE_TEST(panel_program_recall_fences_competing_requests) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    constexpr uint8_t other_slot = 2;
    f.disk.install(Kind::program, other_slot + 1, {}, true);
    f.edit(0, level, -6);
    f.start_save(Kind::program, 0, 1);
    f.run(FatStatus::saved);
    f.edit(0, level, -10);
    assert(f.app.save_preset(Kind::program, 0, {0, other_slot}) == FatStatus::pending);
    f.run(FatStatus::saved);
    f.edit(1, level, -19);
    panel.open("Program");
    panel.turn(1, -1);
    const auto load_label = "E3:Mode E4:ALL";
    const auto confirmation = "PUSH discard edits";
    f.await([&] { return panel.shows(3, load_label); });
    for (uint16_t slot = 1; slot <= other_slot; ++slot) {
        panel.press(SLATE_CONTROL_PUSH);
        f.step();
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == (slot == other_slot ? -10 : -6) && f.sound(1, level) == -19);
        assert(f.app.musical_preset_dirty(Kind::project) && f.app.musical_preset_dirty(Kind::program, 1));
        if (slot != other_slot) {
            panel.turn(1, 1);
            f.await([&] { return panel.shows(3, load_label); });
        }
    }
    panel.turn(1, 1);
    f.await([&] { return panel.shows(2, "Empty slot"); });
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::missing);
    assert(panel.shows(1, "P000 B000 S003") && f.sound(0, level) == -10);
    panel.turn(1, -1);
    f.await([&] { return panel.shows(3, load_label); });
    f.disk.wait = true;
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, "BUSY Loading"));
    feed_application_note(f.app, SLATE_MIDI_DIN, 1, 60, 100);
    render_application_audio(f.app);
    assert(f.synthesis.gate_open(1));
    fake.current_time_us += Fat32::job_duration_us;
    f.run(FatStatus::timeout);
    assert(panel.shows(3, "TIMEOUT") && f.sound(0, level) == -10);
    f.disk.wait = false;
    f.step();
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return panel.shows(3, load_label); });

    f.edit(0, level, -14);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, confirmation));
    assert(f.app.recall_musical_preset(Kind::program, 1, {0, 1}, fake.current_time_us, true) == FatStatus::busy);
    assert(f.app.recall_musical_preset(Kind::project, 0, {0, 2}, fake.current_time_us, true) == FatStatus::busy);
    assert(panel.shows(1, "P000 B000 S002 ----") && panel.shows(3, confirmation));
    panel.press(SLATE_CONTROL_MENU);
    assert(panel.shows(3, load_label) && f.sound(0, level) == -14 && f.sound(1, level) == -19);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, confirmation));
    feed_application_control(f.app, SLATE_MIDI_USB, 0,
                             slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0], 32);
    ApplicationRuntimeTestAccess::service_midi_edit(f.app);
    render_application_audio(f.app);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, confirmation) && f.sound(0, level) == -14);

    panel.press(SLATE_CONTROL_PUSH);
    ++f.disk.media.epoch;
    f.await([&] { return panel.shows(3, load_label); });
    assert(f.sound(0, level) == -14 && f.sound(1, level) == -19);
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    assert(panel.shows(3, confirmation));
    panel.press(SLATE_CONTROL_PUSH);
    lose_panel_input(f.app);
    ApplicationRuntimeTestAccess::service_panel(f.app);
    f.step();
    render_application_audio(f.app);
    assert(!ApplicationRuntimeTestAccess::panel(f.app).browsing_presets() &&
           f.sound(0, level) == -14 && f.sound(1, level) == -19);
}

SLATE_TEST(midi_program_recall_routes_and_fences) {
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    constexpr auto pc = SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE;
    constexpr auto program = midi_group_bit(MidiGroup::program);
    constexpr auto notes = midi_group_bit(MidiGroup::notes);
    for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        LivePresetFixture f;
        const PresetPanel panel{f.app};
        const auto setting = [&](uint32_t parameter, int32_t value, uint8_t timbre = 0) {
            slate_parameter_value native{};
            native.discrete = value;
            assert(f.app.set_config_setting(timbre, parameter, native, fake.current_time_us++));
        };
        const auto cc = [&](uint8_t number, uint8_t value, uint8_t channel = 0) {
            feed_application_control(f.app, port, channel, number, value);
        };
        const auto change = [&](uint8_t slot = 0, uint8_t channel = 0) {
            feed_application_program(f.app, port, channel, slot);
            render_application_audio(f.app);
        };
        const auto install = [&](EngineId engine, float gain, uint16_t slot) {
            preset::Candidate candidate{};
            assert(preset::initialize_candidate(candidate, Kind::program, engine));
            const auto* layout = generated_parameter_layout_for_engine(engine);
            for (uint16_t index = 0; index < layout->count; ++index)
                if (layout->parameters[index] == &slate_parameters[level])
                    candidate.sounds[0].values[index].continuous = gain;
            f.disk.install(Kind::program, slot, encode_fixture(candidate, Kind::program, slot), true);
        };
        setting(preset::din_rx.enable, 1);
        render_application_audio(f.app);
        const auto groups = port == SLATE_MIDI_DIN ? preset::din_rx.groups : preset::usb_rx.groups;
        install(EngineId::subtractive, -6, 1);
        install(EngineId::acid, -9, 2);
        install(EngineId::subtractive, -13, 128);
        f.disk.install(Kind::program, 3, {}, true);
        const auto clock = port == SLATE_MIDI_DIN ? ClockSource::din : ClockSource::usb;
        setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, static_cast<int32_t>(clock));
        feed_application_realtime_at(f.app, port, SLATE_MIDI_START, fake.current_time_us++);
        render_application_audio(f.app);
        assert(f.synthesis.transport().running());
        change();
        f.run(FatStatus::loaded);
        assert(f.synthesis.transport().running() && f.synthesis.transport().source() == clock);
        feed_application_realtime_at(f.app, port, SLATE_MIDI_STOP, fake.current_time_us++);
        render_application_audio(f.app);
        assert(f.sound(0, level) == -6 && !f.app.musical_preset_dirty(Kind::program, 0));
        const float companion = f.sound(1, level);
        // Selectors stay isolated between the two input ports.
        cc(SLATE_MIDI_CC_BANK_SELECT_LSB, 1);
        cc(SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
        feed_application_program(f.app, port == SLATE_MIDI_DIN ? SLATE_MIDI_USB : SLATE_MIDI_DIN, 0, 0);
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -6 && f.sound(1, level) == companion);
        cc(SLATE_MIDI_CC_BANK_SELECT_MSB, 0);
        change(1);
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -9 && f.synthesis.bound_engine(0) == EngineId::acid);
        change(2);
        f.run(FatStatus::missing);
        assert(f.sound(0, level) == -9);
        change(127);
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -13);

        setting(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1, 1);
        change();
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -6 && f.sound(1, level) == -6);
        for (uint8_t mask = 0; mask <= all_timbres_mask; ++mask) {
            for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) setting(pc, (mask & timbre_bit(timbre)) != 0, timbre);
            const auto revision = f.synthesis.musical_revision();
            change(1, 2);
            assert(f.app.musical_preset_status() == FatStatus::loaded);
            change(1);
            if (mask) f.run(FatStatus::loaded);
            const auto current = f.synthesis.musical_revision();
            for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
                const bool adopted = (mask & timbre_bit(timbre)) != 0;
                assert((current.binding[timbre] != revision.binding[timbre]) == adopted);
                if (adopted) assert(f.synthesis.bound_engine(timbre) == EngineId::acid);
            }
            feed_application_note(f.app, port, 0, 60, 92);
            render_application_audio(f.app);
            assert(f.synthesis.gate_open(0) && f.synthesis.gate_open(1));
            feed_application_note(f.app, port, 0, 60, 0);
            render_application_audio(f.app);
            assert(!f.synthesis.gate_open(0) && !f.synthesis.gate_open(1));
        }

        setting(groups, notes);
        change(1);
        assert(f.app.musical_preset_status() == FatStatus::loaded && f.sound(0, level) == -9);
        feed_application_note(f.app, port, 0, 64, 92);
        render_application_audio(f.app);
        assert(f.synthesis.gate_open(0) && f.synthesis.gate_open(1));
        setting(groups, program);
        render_application_audio(f.app);
        feed_application_note(f.app, port, 0, 64, 92);
        change();
        f.run(FatStatus::loaded);
        assert(!f.synthesis.gate_open(0) && !f.synthesis.gate_open(1));
        assert(f.sound(0, level) == -6 && f.sound(1, level) == -6);
        setting(groups, preset::midi_group_all);

        for (uint8_t revoked = 0; revoked < timbre_count; ++revoked) {
            for (const bool staged : {false, true}) {
                change(1);
                f.await([&] { return staged ? f.synthesis.replacement_status() == ReplacementStatus::ready :
                                             f.disk.command.identity != 0; });
                setting(pc, 0, revoked);
                setting(pc, 1, revoked);
                if (staged) render_application_audio(f.app);
                f.run(FatStatus::stale);
                for (uint8_t target = 0; target < timbre_count; ++target) {
                    assert(f.sound(target, level) == -6 && !f.app.musical_preset_dirty(Kind::program, target));
                    assert(ApplicationRuntimeTestAccess::program_address(f.app, target).slot == 1);
                }
            }
        }
        change(1);
        f.await([&] { return f.synthesis.replacement_status() == ReplacementStatus::ready; });
        slate_midi_capture_reset(port);
        render_application_audio(f.app);
        f.run(FatStatus::stale);
        assert(f.sound(0, level) == -6 && f.sound(1, level) == -6);
        render_application_audio(f.app);
        change();
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -6 && f.sound(1, level) == -6);

        f.edit(0, level, -17);
        change(1);
        assert(f.app.musical_preset_status() == FatStatus::confirmation && panel.shows(2, "A+B"));
        change(0);
        assert(panel.shows(1, "Bank 000  Slot 002") && panel.shows(2, "A+B  BUSY"));
        panel.press(SLATE_CONTROL_MENU);
        assert(panel.shows(3, "MIDI CANCELLED") && f.sound(0, level) == -17);
        change(1);
        assert(panel.shows(3, "PUSH discard edits"));
        panel.press(SLATE_CONTROL_PUSH);
        f.run(FatStatus::loaded);
        assert(f.sound(0, level) == -9 && f.sound(1, level) == -9);

        // No MIDI message selects a project: Program Change follows the active project's own Program bank.
        f.start_save(Kind::project, 0, 1);
        f.run(FatStatus::saved);
        f.start_save(Kind::project, 0, 3);
        f.run(FatStatus::saved);
        assert(ApplicationRuntimeTestAccess::active_project(f.app) == 2);
        cc(SLATE_MIDI_CC_BANK_SELECT_MSB, 0);
        cc(SLATE_MIDI_CC_BANK_SELECT_LSB, 0);
        change(0);
        f.run(FatStatus::missing);
        assert(ApplicationRuntimeTestAccess::active_project(f.app) == 2);
        f.start_load(Kind::project, 0, 1);
        f.run(FatStatus::loaded);
        assert(ApplicationRuntimeTestAccess::active_project(f.app) == 0);
        change(1);
        f.run(FatStatus::loaded);
        assert(f.synthesis.bound_engine(0) == EngineId::acid && f.synthesis.bound_engine(1) == EngineId::acid);

        constexpr auto cutoff = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
        setting(pc, 0, 0);
        const float initial = f.sound(0, cutoff);
        cc(slate_parameters[cutoff].cc[0], 24);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        const float coarse = f.sound(0, cutoff);
        assert(coarse != initial && f.sound(1, cutoff) == coarse);
        constexpr auto midpoint = UINT16_C(1) << (SLATE_PARAMETER_MIDI_FINE_VALUE_BITS - 1);
        send_application_nrpn(f.app, port, 0, application_nrpn_address(cutoff), midpoint,
                              SLATE_PARAMETER_MIDI_FINE_VALUE_BITS);
        drain_application_edits(f.app);
        render_application_audio(f.app);
        assert(f.sound(0, cutoff) != coarse && f.sound(1, cutoff) == f.sound(0, cutoff));
    }
}

SLATE_TEST(panel_overwrites_crc_damaged_program) {
    LivePresetFixture f;
    constexpr uint16_t slot = 1;
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    f.start_save(Kind::program, 0, slot);
    f.run(FatStatus::saved);
    auto& sector = f.disk.blocks[f.disk.file_sector(Kind::program, slot, true)];
    sector[fat32_test::crc_offset] ^= 1;
    f.start_load(Kind::program, 0, slot);
    f.run(FatStatus::damaged);
    f.edit(0, level, -9);

    auto& panel = ApplicationRuntimeTestAccess::panel(f.app);
    PanelConfig config{};
    config.operation = &ApplicationRuntimeTestAccess::operation(f.app);
    const auto press = [&](uint8_t control) {
        panel.accept({0, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0}, f.synthesis, {}, config);
    };
    const auto turn = [&](uint8_t control, int8_t delta) {
        panel.accept({0, SLATE_PANEL_ENCODER_DELTA, control, delta, 0}, f.synthesis, {}, config);
    };
    const auto shows_help = [&](const char* text) {
        ApplicationStatus display{};
        panel.render(display, f.synthesis, config);
        return std::strncmp(display.cells + 3 * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    const auto writes = f.disk.writes;
    press(SLATE_CONTROL_MENU);
    turn(0, 3);
    press(SLATE_CONTROL_PUSH);
    turn(2, 1);
    f.await([&] { return shows_help("PUSH Save"); });
    press(SLATE_CONTROL_PUSH);
    f.await([&] { return shows_help("PUSH Overwrite"); });
    assert(f.disk.writes == writes);
    press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);

    f.edit(0, level, -12);
    f.start_load(Kind::program, 0, slot);
    f.run(FatStatus::loaded);
    assert(f.sound(0, level) == -9);
}

SLATE_TEST(panel_names_init_program) {
    LivePresetFixture f;
    auto& panel = ApplicationRuntimeTestAccess::panel(f.app);
    PanelConfig config{};
    config.operation = &ApplicationRuntimeTestAccess::operation(f.app);
    const auto press = [&](uint8_t control) {
        panel.accept({0, SLATE_PANEL_BUTTON_EDGE, control, SLATE_PANEL_PRESSED, 0}, f.synthesis, {}, config);
    };
    const auto turn = [&](uint8_t control, int8_t steps) {
        panel.accept({0, SLATE_PANEL_ENCODER_DELTA, control, steps, 0}, f.synthesis, {}, config);
    };
    const auto shows = [&](unsigned row, const char* text) {
        ApplicationStatus display{};
        panel.render(display, f.synthesis, config);
        return std::strncmp(display.cells + row * SLATE_DISPLAY_COLUMNS, text, std::strlen(text)) == 0;
    };
    press(SLATE_CONTROL_MENU);
    turn(0, 3);
    press(SLATE_CONTROL_PUSH);
    turn(2, 1);
    f.await([&] { return shows(3, "PUSH Save"); });
    turn(3, 1);
    f.step();
    assert(shows(1, "INIT"));
    turn(3, 1);
    turn(0, 127);
    turn(2, 127);
    turn(0, 127);
    turn(1, 'Z' - ' ');
    turn(0, 1);
    turn(2, 1);
    constexpr char full_name[] = "INIT               Z";
    static_assert(sizeof(full_name) == preset::program_name_bytes + 1);
    assert(shows(1, full_name));
    press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);
    turn(2, -1);
    f.await([&] { return shows(2, full_name) && shows(3, "E3:Mode"); });
    assert(shows(1, "P000 B000 S001 BASS"));
    press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::loaded);
    turn(1, 1);
    turn(2, 1);
    f.await([&] { return shows(3, "PUSH Save"); });
    turn(3, 1);
    f.step();
    assert(shows(1, full_name));
    turn(1, 1);
    f.disk.fail_write = f.disk.writes + 1;
    press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::write_fail);
    turn(1, -1);
    f.await([&] { return shows(3, "PUSH Save"); });
    turn(3, 1);
    f.step();
    assert(shows(1, full_name));
}

SLATE_TEST(panel_audition_plays_and_restores_the_working_sound) {
    for (bool dirty : {false, true}) {
        LivePresetFixture f;
        auto& panel = ApplicationRuntimeTestAccess::panel(f.app);
        auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
        constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
        f.edit(0,level,-9);
        f.start_save(Kind::program,0,1);f.run(FatStatus::saved);
        slate_parameter_value acid{};
        acid.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID;
        assert(select_engine(f.synthesis, 0,acid,true)==ControlStageStatus::staged);
        render_application_audio(f.app);
        f.edit(0,level,-14);
        f.start_save(Kind::program,0,2);f.run(FatStatus::saved);
        const LinearPhrase phrase{{{LinearStepKind::note, 5, 100}}, 1};
        assert(handoff.replace_linear_phrase(0,phrase));
        f.setting(0,SLATE_PARAMETER_LINEAR_MODE,SLATE_PARAMETER_LINEAR_MODE_LINEAR);
        f.start_save(Kind::project,0,1);f.run(FatStatus::saved);
        if (dirty) f.edit(0,level,-18);
        const auto original=f.sound(0,level), companion=f.sound(1,level);
        const auto writes=f.disk.writes;
        if (dirty) {
            slate_parameter_value clock{};
            clock.discrete=SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
            assert(handoff.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE,clock,fake.current_time_us));
            feed_application_realtime_at(f.app,SLATE_MIDI_DIN,SLATE_MIDI_START,fake.current_time_us);
        } else handoff.command_transport(TransportCommand::start);
        render_application_audio(f.app);
        uint32_t last_pulse=fake.current_time_us;
        uint32_t audio_time=fake.current_time_us;
        const auto play=[&]{
            constexpr uint32_t external_clock_interval_us = 25u * SLATE_MICROSECONDS_PER_MILLISECOND;
            audio_time+=uint64_t{SLATE_AUDIO_BLOCK_FRAMES}*SLATE_AUDIO_FRAME_CYCLES*
                             SLATE_MICROSECONDS_PER_SECOND/SLATE_CORE_CLOCK_HZ;
            fake.current_time_us=audio_time;
            if (dirty && fake.current_time_us-last_pulse>=external_clock_interval_us) {
                last_pulse+=external_clock_interval_us;
                feed_application_realtime_at(f.app,SLATE_MIDI_DIN,SLATE_MIDI_CLOCK,last_pulse);
            }
            render_application_audio(f.app);
        };
        PanelConfig config{};
        config.operation = &ApplicationRuntimeTestAccess::operation(f.app);
        auto press=[&](uint8_t control){panel.accept({0,SLATE_PANEL_BUTTON_EDGE,control,SLATE_PANEL_PRESSED,0},f.synthesis,{},config);};
        auto turn=[&](uint8_t control,int8_t delta){panel.accept({0,SLATE_PANEL_ENCODER_DELTA,control,delta,0},f.synthesis,{},config);};
        auto shows=[&](const char* text){
            ApplicationStatus display{};
            panel.render(display,f.synthesis,config);
            return std::strncmp(display.cells+3*SLATE_DISPLAY_COLUMNS,text,std::strlen(text))==0;
        };
        auto hear=[&]{
            f.await([&]{
                play();
                return shows("PUSH Keep");
            });
        };
        press(SLATE_CONTROL_MENU);turn(0, 3);press(SLATE_CONTROL_PUSH);turn(2,-1);hear();
        assert(f.synthesis.bound_engine(0)==EngineId::subtractive && f.sound(0,level)==-9);
        f.await([&]{play();return handoff.gate_open(0);});
        turn(1,1);hear();
        assert(f.synthesis.bound_engine(0)==EngineId::acid && f.sound(0,level)==-14);
        turn(1,-1);hear();
        if (dirty) {
            turn(1,1);f.step();
        }
        press(SLATE_CONTROL_MENU);
        f.await([&]{
            play();
            return f.synthesis.bound_engine(0)==EngineId::acid && f.sound(0,level)==original &&
                   f.app.musical_preset_status()==FatStatus::ready;
        });
        assert(f.app.musical_preset_dirty(Kind::program,0)==dirty);
        assert(f.app.musical_preset_dirty(Kind::project)==dirty);
        assert(handoff.transport().running() && handoff.sequencer().committed_phrase(0)->steps[0]==phrase.steps[0]);
        assert(f.sound(1,level)==companion);
        press(SLATE_CONTROL_PUSH);turn(2,-1);hear();
        press(SLATE_CONTROL_PUSH);f.step();
        assert(shows("Loaded") && !panel.auditioning(&ApplicationRuntimeTestAccess::operation(f.app)) &&
               !f.app.musical_preset_dirty(Kind::program,0));
        press(SLATE_CONTROL_MENU);f.step();
        assert(f.synthesis.bound_engine(0)==EngineId::subtractive && f.sound(0,level)==-9);
        press(SLATE_CONTROL_PUSH);turn(1,1);turn(2,-1);hear();
        assert(f.synthesis.bound_engine(0)==EngineId::acid);
        f.disk.media.state=MediaState::absent;
        f.await([&]{
            play();
            return f.synthesis.bound_engine(0)==EngineId::subtractive && f.sound(0,level)==-9;
        });
        assert(f.disk.writes==writes);
    }
}

SLATE_TEST(live_program_save_and_recall) {
    LivePresetFixture f;
    constexpr auto parameter = SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL;
    f.edit(0, parameter, .625f);
    f.start_save(Kind::program, 0, 1);
    assert(f.app.save_preset(Kind::program, 1, {0, 2}) == FatStatus::busy);
    f.edit(1, parameter, .375f);
    f.run(FatStatus::saved);
    assert(!f.app.musical_preset_dirty(Kind::program, 0));
    assert(f.app.musical_preset_dirty(Kind::program, 1));
    assert(f.app.musical_preset_dirty(Kind::project));

    slate_parameter_value choice{};
    choice.discrete = SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID;
    assert(select_engine(f.synthesis, 0, choice, true) == ControlStageStatus::staged);
    render_application_audio(f.app);
    f.start_save(Kind::program, 0, 2);
    f.run(FatStatus::saved);

    f.start_load(Kind::program, 0, 1);
    f.run(FatStatus::loaded);
    assert(f.synthesis.bound_engine(0) == EngineId::subtractive && f.sound(0, parameter) == .625f);
    f.edit(0, parameter, .5f);
    assert(f.app.recall_musical_preset(Kind::program, 0, {0, 1}, fake.current_time_us, false) == FatStatus::confirmation);
    const auto generation = f.synthesis.sound_incarnation(0);
    f.start_load(Kind::program, 0, 1);
    f.run(FatStatus::loaded);
    assert(f.synthesis.sound_incarnation(0) == generation + 1 && f.sound(0, parameter) == .625f);
    assert(f.sound(1, parameter) == .375f);
    f.start_load(Kind::program, 1, 2);
    f.run(FatStatus::loaded);
    assert(f.synthesis.bound_engine(1) == EngineId::acid && f.sound(0, parameter) == .625f);
    assert(!f.app.musical_preset_dirty(Kind::program, 0) && !f.app.musical_preset_dirty(Kind::program, 1));
    f.disk.blocks[f.disk.file_sector(Kind::program, 1, true)][fat32_test::crc_offset] ^= 1;
    f.start_load(Kind::program, 1, 1);
    f.run(FatStatus::damaged);
    assert(f.synthesis.bound_engine(1) == EngineId::acid && f.sound(0, parameter) == .625f);
    assert(f.app.musical_preset_dirty(Kind::project));
}

SLATE_TEST(performance_save_uses_committed_content) {
    LivePresetFixture f;
    auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
    const LinearStep original{LinearStepKind::note, 4, 98};
    const LinearStep edited{LinearStepKind::note, -3, 81};
    const LinearStep rest{LinearStepKind::rest, 0, 100};
    const LinearPhrase phrase{{original}, 1};
    f.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    f.setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 64);
    assert(handoff.replace_linear_phrase(0, phrase));
    const auto identity = handoff.sequencer().phrase_identity(0);
    handoff.command_transport(TransportCommand::start);
    assert(handoff.edit_linear_step(0, 0, rest));
    assert(handoff.sequencer().pending(0));
    f.start_save(Kind::project, 0, 1);
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.edit_linear_step(0, 0, edited));
    assert(handoff.sequencer().phrase_identity(0) == identity);
    f.run(FatStatus::saved);
    assert(f.app.musical_preset_dirty(Kind::project));

    handoff.command_transport(TransportCommand::start);
    for (unsigned blocks = 0; handoff.sequencer().pending(0); ++blocks) {
        assert(blocks < 256);
        render_application_audio(f.app);
    }
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.sequencer().committed_phrase(0)->steps[0] == edited);
    assert(f.app.musical_preset_dirty(Kind::project));

    assert(handoff.capture_action(0, CaptureAction::arm));
    assert(handoff.capture_action(0, CaptureAction::rest));
    f.start_save(Kind::project, 0, 2);
    f.run(FatStatus::saved);
    assert(!f.app.musical_preset_dirty(Kind::project));
    assert(handoff.sequencer().capture_owner() == 0 && handoff.sequencer().draft_length() == 1);
    assert(handoff.capture_action(0, CaptureAction::cancel));

    handoff.command_transport(TransportCommand::start);
    assert(handoff.edit_linear_step(0, 0, rest));
    assert(f.app.save_preset(Kind::project, 0, {0, 1}) == FatStatus::pending);
    f.step(); // Capture A.
    render_application_audio(f.app);
    assert(handoff.sequencer().committed_phrase(0)->steps[0] == rest);
    f.run(FatStatus::busy);
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.replace_linear_phrase(1, phrase));
    f.start_load(Kind::project, 0, 1);
    f.run(FatStatus::loaded);
    assert(!handoff.transport().running() && handoff.sequencer().committed_phrase(0)->steps[0] == original);
    assert(!handoff.sequencer().committed_phrase(1) && !handoff.sequencer().pending(0));
    assert(!f.app.musical_preset_dirty(Kind::project));
    f.start_load(Kind::project, 0, 2);
    f.run(FatStatus::loaded);
    assert(handoff.sequencer().committed_phrase(0)->steps[0] == edited);
    slate_parameter_value root{};
    assert(handoff.sequencer().read_setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, root) && root.discrete == 64);
    handoff.command_transport(TransportCommand::start);
    render_application_audio(f.app);
    assert(handoff.gate_open(0) && !handoff.gate_open(1));
}

SLATE_TEST(performance_save_with_unchanged_pending_phrase_stays_dirty) {
    LivePresetFixture f;
    auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
    const LinearPhrase phrase{{{LinearStepKind::note, 4, 98}}, 1};
    const LinearStep rest{LinearStepKind::rest, 0, 100};
    f.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    assert(handoff.replace_linear_phrase(0, phrase));
    handoff.command_transport(TransportCommand::start);
    assert(handoff.edit_linear_step(0, 0, rest));
    assert(handoff.sequencer().pending(0));
    feed_application_control(f.app, SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 19);
    f.start_save(Kind::project, 0, 2);
    f.run(FatStatus::saved);
    assert(ApplicationRuntimeTestAccess::active_project(f.app) == 1);
    assert(!f.app.bank_selection(SLATE_MIDI_USB, 0).lsb_valid);
    assert(handoff.sequencer().pending(0));
    assert(f.app.musical_preset_dirty(Kind::project));
}

SLATE_TEST(failed_second_preparation_preserves_both_live_sounds) {
    for (const bool busy : {false, true}) {
        LivePresetFixture f;
        f.start_save(Kind::project, 0, 1);
        f.run(FatStatus::saved);
        auto& synthesis = f.synthesis;
        const auto* a = synthesis.active_controls(0);
        const auto* b = synthesis.active_controls(1);
        const auto note = [](uint32_t generation, uint8_t key) {
            return TimedEngineNoteAction{{generation, EngineActionKind::note_on, StepKind::none,
                SharedPitchService::from_key(key), 100, 0, 0}, 0};
        };
        const auto held_a = KernelStateProbe::kernel(synthesis).admit_note(0, note(synthesis.sound_incarnation(0), 60),
                                                         SLATE_AUDIO_BLOCK_FRAMES).handle;
        const auto held_b = KernelStateProbe::kernel(synthesis).admit_note(1, note(synthesis.sound_incarnation(1), 67),
                                                         SLATE_AUDIO_BLOCK_FRAMES).handle;
        assert(held_a.slot_incarnation && held_b.slot_incarnation);
        f.start_load(Kind::project, 0, 1);
        f.await([&] { return KernelStateProbe::kernel(synthesis).replacement_mask() == timbre_bit(0); });
        f.step(); // A is prepared, B is next.
        if (busy) {
            slate_parameter_value changed{};
            changed.continuous = .5f;
            assert(synthesis.set_parameter(1, SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL, changed) ==
                   ControlStageStatus::staged);
        } else {
            f.disk.media.state = MediaState::absent;
            ++f.disk.media.epoch;
        }
        f.run(busy ? FatStatus::busy : FatStatus::stale);
        assert(synthesis.active_controls(0) == a && synthesis.active_controls(1) == b);
        assert(KernelStateProbe::kernel(synthesis).replacement_mask() == 0 && synthesis.pending_controls(0) == nullptr);
        assert(KernelStateProbe::kernel(synthesis).primary_handle(0).slot_incarnation == held_a.slot_incarnation);
        assert(KernelStateProbe::kernel(synthesis).primary_handle(1).slot_incarnation == held_b.slot_incarnation);
    }
}

SLATE_TEST(second_retirement_fault_rejects_the_whole_recall) {
    LivePresetFixture f;
    f.start_save(Kind::project, 0, 1);
    f.run(FatStatus::saved);
    auto& synthesis = f.synthesis;
    auto& handoff = slate::KernelStateProbe::handoff(synthesis);
    AcidPatternPayload original[acid_adoption_payload_count]{};
    for (uint8_t index = 0; index < acid_adoption_payload_count; ++index) {
        const auto timbre = static_cast<uint8_t>(index / preset::acid_working_slot_count);
        const auto slot = static_cast<uint8_t>(index % preset::acid_working_slot_count);
        const auto* resident = handoff.acid_resident(timbre);
        original[index] = resident->payloads[slot];
    }
    const LinearPhrase phrase{{{LinearStepKind::note, 3, 100}}, 1};
    assert(handoff.replace_linear_phrase(0, phrase));
    f.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    handoff.command_transport(TransportCommand::start);
    render_application_audio(f.app);
    assert(handoff.gate_open(0));
    const auto* a = synthesis.active_controls(0);
    const auto* b = synthesis.active_controls(1);
    f.start_load(Kind::project, 0, 1);
    f.await([&] { return handoff.replacement_status() == ReplacementStatus::ready ||
                         handoff.replacement_status() == ReplacementStatus::fading; });
    render_application_audio(f.app);
    assert(handoff.replacement_status() == ReplacementStatus::fading);
    auto engine = *ProductionEngineSet::find(EngineId::subtractive);
    auto broken = *engine.operations;
    broken.reset_timbre = [](void*, void*) { return EngineOpStatus::invariant_fault; };
    engine.operations = &broken;
    KernelStateProbe::substitute_engine_operations(KernelStateProbe::kernel(synthesis), 1, engine);
    f.run(FatStatus::recall_fault);
    assert(synthesis.active_controls(0) == a && synthesis.active_controls(1) == b);
    assert(!synthesis.pending_controls(0) && !synthesis.pending_controls(1));
    assert(synthesis.bound_engine(0) == EngineId::unbound &&
           synthesis.bound_engine(1) == EngineId::unbound);
    assert(handoff.sequencer().length(0) == 1 && handoff.transport().running());
    for (uint8_t index = 0; index < acid_adoption_payload_count; ++index) {
        const auto timbre = static_cast<uint8_t>(index / preset::acid_working_slot_count);
        const auto slot = static_cast<uint8_t>(index % preset::acid_working_slot_count);
        const auto* resident = handoff.acid_resident(timbre);
        const auto& restored = resident->payloads[slot];
        assert(std::memcmp(&restored, &original[index], sizeof(restored)) == 0);
    }
    assert(f.app.musical_preset_dirty(Kind::project));
    KernelStateProbe::substitute_engine_operations(KernelStateProbe::kernel(synthesis), 1,
        *ProductionEngineSet::find(EngineId::subtractive));
    f.start_load(Kind::project, 0, 1);
    f.run(FatStatus::loaded);
    assert(handoff.sequencer().length(0) == 0 && !handoff.transport().running());
}

SLATE_TEST(acid_performance_adoption_rolls_back_partial_payloads) {
    LivePresetFixture f;
    auto playing_slot = discrete(1);
    assert(!f.synthesis.set_linear_setting(0, SLATE_PARAMETER_ACID_PLAYING_SLOT, playing_slot));
    preset::Candidate incoming{};
    assert(preset::initialize_candidate(incoming, Kind::project));
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        for (uint8_t slot = 0; slot < preset::acid_working_slot_count; ++slot)
            incoming.acid_working_patterns[timbre][slot].pitch[0] = acid_pack_pitch(1, 0, false, false);
    }
    f.disk.install(Kind::project, 1, encode_fixture(incoming, Kind::project, 1), true);
    AcidPatternPayload original[acid_adoption_payload_count]{};
    const auto snapshot = [&] {
        for (uint8_t index = 0; index < acid_adoption_payload_count; ++index) {
            const auto timbre = static_cast<uint8_t>(index / preset::acid_working_slot_count);
            const auto slot = static_cast<uint8_t>(index % preset::acid_working_slot_count);
            const auto* resident = f.synthesis.acid_resident(timbre);
            original[index] = resident->payloads[slot];
        }
    };
    const auto restored = [&] {
        for (uint8_t index = 0; index < acid_adoption_payload_count; ++index) {
            const auto timbre = static_cast<uint8_t>(index / preset::acid_working_slot_count);
            const auto slot = static_cast<uint8_t>(index % preset::acid_working_slot_count);
            const auto* resident = f.synthesis.acid_resident(timbre);
            const auto& payload = resident->payloads[slot];
            assert(std::memcmp(&payload, &original[index], sizeof(payload)) == 0);
        }
    };
    snapshot();

    f.start_load(Kind::project, 0, 1);
    f.await([&] {
        return ApplicationRuntimeTestAccess::sequence_transition_active(f.app) &&
               ApplicationRuntimeTestAccess::staged_acid_payloads(f.app) == 4;
    });
    ApplicationRuntimeTestAccess::fail_preset(f.app, FatStatus::stale);
    f.await([&] { return f.app.musical_preset_status() != FatStatus::pending; });
    assert(f.app.musical_preset_status() == FatStatus::stale);
    restored();
    assert(!f.synthesis.project_candidate_fenced(
        ApplicationRuntimeTestAccess::preset_candidate(f.app)));

}

SLATE_TEST(invalid_sound_before_sequence_fence_preserves_live_input) {
    LivePresetFixture f;
    auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
    const LinearPhrase phrase{{{LinearStepKind::note, 0, 100}}, 1};
    assert(handoff.replace_linear_phrase(0, phrase));
    f.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_LINEAR);
    handoff.command_transport(TransportCommand::start);
    feed_application_note(f.app, SLATE_MIDI_USB, handoff.receive_channel(0), 60, 100);
    render_application_audio(f.app);
    assert(handoff.transport().running() && handoff.gate_open(0));
    assert(handoff.input_metrics(0).held_count == 1);

    preset::Candidate incoming{};
    assert(preset::initialize_candidate(incoming, Kind::project));
    auto encoded = encode_fixture(incoming, Kind::project, 1);
    encoded[encoded.size() / 2] ^= 1;
    f.disk.install(Kind::project, 1, encoded, true);
    f.start_load(Kind::project, 0, 1);
    f.run(FatStatus::damaged);
    assert(handoff.transport().running() && handoff.gate_open(0));
    assert(handoff.input_metrics(0).held_count == 1);
    assert(KernelStateProbe::kernel(f.synthesis).replacement_mask() == 0);
    assert(!handoff.project_candidate_fenced(ApplicationRuntimeTestAccess::preset_candidate(f.app)));
}

SLATE_TEST(performance_recall_commits_after_external_changes_at_fence) {
    LivePresetFixture f;
    PresetPanel panel{f.app};
    preset::Candidate incoming{};
    assert(preset::initialize_candidate(incoming, Kind::project));
    incoming.acid_working_patterns[0][0].pitch[0] = acid_pack_pitch(3, 0, false, false);
    f.disk.install(Kind::project, 1, encode_fixture(incoming, Kind::project, 1), true);
    panel.open("Projects");
    f.await([&] { return panel.shows(3, "PUSH Load    E3:Mode"); });
    panel.press(SLATE_CONTROL_PUSH);
    auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
    f.await([&] {
        return handoff.project_candidate_fenced(ApplicationRuntimeTestAccess::preset_candidate(f.app));
    });

    panel.press(SLATE_CONTROL_MENU);
    f.disk.media.state = MediaState::absent;
    ++f.disk.media.epoch;
    f.run(FatStatus::loaded);
    assert(f.app.musical_preset_status() == FatStatus::loaded);
    assert(f.synthesis.acid_resident(0)->payloads[0].pitch[0] ==
           incoming.acid_working_patterns[0][0].pitch[0]);
    assert(!handoff.project_candidate_fenced(ApplicationRuntimeTestAccess::preset_candidate(f.app)));
}

SLATE_TEST(midi_pattern_recall_preserves_working_state) {
    constexpr auto port = SLATE_MIDI_USB;
    constexpr auto pat = SLATE_PARAMETER_MIDI_PATTERN_RECEIVE;
    for (const auto kind : {Kind::acid_pattern, Kind::linear_pattern, Kind::euclidean_pattern}) {
        LivePresetFixture f;
        auto& handoff = slate::KernelStateProbe::handoff(f.synthesis);
        const auto configure = [&](uint32_t id, int32_t value, uint8_t timbre = 0) {
            slate_parameter_value native{};
            native.discrete = value;
            assert(f.app.set_config_setting(timbre, id, native, fake.current_time_us++));
            render_application_audio(f.app);
        };
        slate_parameter_value value{};
        assert(f.app.read_config_setting(0, pat, value) && value.discrete == 0);
        configure(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1, 1);
        const auto mode = kind == Kind::acid_pattern ? SLATE_PARAMETER_LINEAR_MODE_ACID :
                          kind == Kind::linear_pattern ? SLATE_PARAMETER_LINEAR_MODE_LINEAR :
                                                         SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT;
        f.setting(0, SLATE_PARAMETER_LINEAR_MODE, mode);
        f.setting(1, SLATE_PARAMETER_LINEAR_MODE, kind == Kind::acid_pattern ?
                  SLATE_PARAMETER_LINEAR_MODE_LINEAR : SLATE_PARAMETER_LINEAR_MODE_ACID);
        render_application_audio(f.app);
        preset::Candidate candidate{};
        assert(preset::initialize_candidate(candidate, kind));
        if (kind == Kind::acid_pattern) candidate.pattern.pitch[0] = acid_pack_pitch(7, 2, true, true);
        if (kind == Kind::linear_pattern) {
            candidate.phrases[0].length = 1;
            candidate.phrases[0].steps[0] = {LinearStepKind::note, 7, 111};
        }
        if (kind == Kind::euclidean_pattern) {
            EuclideanSettings rhythm{};
            assert(preset::read_euclidean_rhythm(candidate, 0, rhythm));
            rhythm.steps = 7; rhythm.pulses = 3;
            preset::store_euclidean_rhythm(candidate, 0, rhythm);
        }
        f.disk.container(kind, static_cast<unsigned>(kind), true);
        f.disk.install(kind, 1, encode_fixture(candidate, kind, 1), true);
        f.disk.install(kind, 2, {}, true);
        auto damaged = encode_fixture(candidate, kind, 3);
        damaged.back() ^= 1;
        f.disk.install(kind, 3, damaged, true);
        AcidPatternPayload acid_before{};
        assert(handoff.copy_acid_working_pattern(0, 0, acid_before));
        LinearPhrase linear_before{};
        if (const auto* phrase = handoff.sequencer().accepted_phrase(0)) linear_before = *phrase;
        EuclideanSettings euclidean_before{};
        assert(handoff.sequencer().euclidean_settings(0, euclidean_before));
        const auto before = f.synthesis.musical_revision();
        const uint8_t library = kind == Kind::acid_pattern ? 1 : kind == Kind::linear_pattern ? 2 : 3;
        feed_application_control(f.app, port, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, library);
        feed_application_program(f.app, port, 0, 0);
        assert(!ApplicationRuntimeTestAccess::preset_active(f.app));
        configure(pat, 1);
        configure(pat, 1, 1);
        feed_application_program(f.app, port, 0, 0);
        f.run(FatStatus::loaded);
        const auto assert_working = [&] {
            const auto active = handoff.sequencer().active_library_source(0);
            assert(active.valid && active.kind == static_cast<uint8_t>(kind) && active.bank == 0 && active.slot == 1);
            assert(!handoff.sequencer().active_library_source(1).valid);
            AcidPatternPayload after{};
            assert(handoff.copy_acid_working_pattern(0, 0, after));
            assert(std::memcmp(&after, &acid_before, sizeof(after)) == 0);
            const auto* phrase = handoff.sequencer().accepted_phrase(0);
            if (linear_before.length == 0) assert(phrase == nullptr || phrase->length == 0);
            else {
                assert(phrase != nullptr && phrase->length == linear_before.length);
                for (uint8_t step = 0; step < phrase->length; ++step)
                    assert(phrase->steps[step] == linear_before.steps[step]);
            }
            EuclideanSettings rhythm{};
            assert(handoff.sequencer().euclidean_settings(0, rhythm));
            assert(preset::euclidean_crc32(rhythm) == preset::euclidean_crc32(euclidean_before));
            const auto current = f.synthesis.musical_revision();
            assert(current.binding[0] == before.binding[0] && current.binding[1] == before.binding[1]);
            PresetLifecycle::PatternSourceStatus source{};
            assert(ApplicationRuntimeTestAccess::pattern_source_status(f.app, kind, 0, 0, source) && !source.linked);
        };
        assert_working();
        feed_application_program(f.app, port, 0, 1);
        f.run(FatStatus::missing);
        assert_working();
        feed_application_program(f.app, port, 0, 2);
        f.run(FatStatus::damaged);
        assert_working();
        feed_application_control(f.app, port, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 2);
        feed_application_program(f.app, port, 0, 0);
        f.run(FatStatus::missing);
        assert_working();
        feed_application_control(f.app, port, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 5);
        feed_application_program(f.app, port, 0, 0);
        assert(!ApplicationRuntimeTestAccess::preset_active(f.app));
        assert_working();
    }
}

SLATE_TEST(midi_recall_fifo_order_and_invalidation) {
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    constexpr auto pc = SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE;
    constexpr auto usb = SLATE_MIDI_USB;
    const auto set = [](LivePresetFixture& f, uint32_t id, int32_t value, uint8_t timbre = 0) {
        slate_parameter_value native{};
        native.discrete = value;
        assert(f.app.set_config_setting(timbre, id, native, fake.current_time_us++));
        render_application_audio(f.app);
    };
    const auto install = [](LivePresetFixture& f, uint16_t slot, float gain, unsigned bank = 0) {
        preset::Candidate candidate{};
        assert(preset::initialize_candidate(candidate, Kind::program));
        const auto* layout = generated_parameter_layout_for_engine(candidate.sounds[0].engine);
        for (uint16_t i = 0; i < layout->count; ++i)
            if (layout->parameters[i] == &slate_parameters[level]) candidate.sounds[0].values[i].continuous = gain;
        f.disk.install(Kind::program, slot, encode_fixture(candidate, Kind::program, slot), true, 0, bank);
    };
    {
        LivePresetFixture f;
        for (uint16_t slot = 1; slot <= 10; ++slot) install(f, slot, -static_cast<float>(slot));
        feed_application_program(f.app, usb, 0, 0);
        for (uint8_t slot = 1; slot <= 8; ++slot) feed_application_program(f.app, usb, 0, slot);
        assert(ApplicationRuntimeTestAccess::queued_recalls(f.app) == 8);
        feed_application_program(f.app, usb, 0, 9);
        assert(ApplicationRuntimeTestAccess::queued_recalls(f.app) == 8);
        assert(ApplicationRuntimeTestAccess::panel(f.app).program_change_status() == FatStatus::busy);
        std::vector<int> observed;
        float prior = f.sound(0, level);
        f.await([&] {
            render_application_audio(f.app);
            const auto gain = f.sound(0, level);
            if (gain != prior) { observed.push_back(static_cast<int>(-gain)); prior = gain; }
            return ApplicationRuntimeTestAccess::queued_recalls(f.app) == 0 &&
                   !ApplicationRuntimeTestAccess::preset_active(f.app);
        });
        assert((observed == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9}));
    }
    {
        LivePresetFixture f;
        install(f, 1, -6);
        f.disk.bank_folder(0, 1);
        f.disk.container(Kind::program, 0, true, 0, 1);
        install(f, 2, -12, 1);
        set(f, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1, 1);
        feed_application_program(f.app, usb, 0, 0);
        // A queued recall keeps the bank selected when it arrived.
        feed_application_control(f.app, usb, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 1);
        feed_application_program(f.app, usb, 0, 1);
        assert(ApplicationRuntimeTestAccess::queued_recalls(f.app) == 1);
        set(f, pc, 0, 0);
        set(f, pc, 1, 0);
        const auto selector = f.app.bank_selection(usb, 0);
        assert(selector.lsb_valid && selector.lsb == 1);
        f.await([&] {
            render_application_audio(f.app);
            return !ApplicationRuntimeTestAccess::preset_active(f.app) && ApplicationRuntimeTestAccess::queued_recalls(f.app) == 0;
        });
        assert(f.sound(0, level) != -12 && f.sound(1, level) == -12);
    }
    {
        LivePresetFixture f;
        install(f, 1, -6);
        install(f, 2, -12);
        feed_application_program(f.app, usb, 0, 0);
        feed_application_program(f.app, usb, 0, 1);
        slate_midi_capture_reset(usb);
        render_application_audio(f.app);
        f.await([&] {
            render_application_audio(f.app);
            return !ApplicationRuntimeTestAccess::preset_active(f.app) && ApplicationRuntimeTestAccess::queued_recalls(f.app) == 0;
        });
        assert(f.sound(0, level) != -6 && f.sound(0, level) != -12);
    }
}

// Program Change reaches every bank, and each timbre's address follows loads, saves and its Project.
SLATE_TEST(program_bank_recall_and_project_address) {
    using Access = ApplicationRuntimeTestAccess;
    using Address = preset::CatalogAddress;
    constexpr auto level = SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
    constexpr auto usb = SLATE_MIDI_USB;
    LivePresetFixture f;
    PresetPanel panel{f.app};
    f.disk.bank_folder(0, 1);
    f.disk.container(Kind::program, 0, true, 0, 1);
    preset::Candidate stored{};
    assert(preset::initialize_candidate(stored, Kind::program));
    stored.name = {"Bank One", 1};
    f.disk.install(Kind::program, 5, encode_fixture(stored, Kind::program, 5), true, 0, 1);
    const auto address = [&](uint8_t timbre) { return Access::program_address(f.app, timbre); };
    const auto change = [&](uint8_t bank, uint8_t program, FatStatus expected) {
        feed_application_control(f.app, usb, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, bank);
        feed_application_program(f.app, usb, 0, program);
        render_application_audio(f.app);
        f.run(expected);
    };
    assert((address(0) == Address{0, 1} && address(1) == Address{0, 1}));
    f.edit(0, level, -8);
    f.start_save(Kind::program, 0, 2);
    f.run(FatStatus::saved);
    assert((address(0) == Address{0, 2}));
    change(1, 4, FatStatus::loaded);
    assert((address(0) == Address{1, 5} && address(1) == Address{0, 1}));
    assert(std::strcmp(Access::sound_name(f.app, 0), "Bank One") == 0);
    for (const uint8_t bank : {uint8_t{0}, uint8_t{2}}) change(bank, 4, bank ? FatStatus::missing : FatStatus::damaged);
    assert((address(0) == Address{1, 5}));

    // The Project keeps the addresses; they are not part of its unsaved state.
    f.start_save(Kind::project, 0, 1);
    f.run(FatStatus::saved);
    f.disk.bank_folder(0, 2);
    f.disk.container(Kind::program, 0, true, 0, 2);
    assert(f.app.save_preset(Kind::program, 1, {2, 9}) == FatStatus::pending);
    f.run(FatStatus::saved);
    assert((address(1) == Address{2, 9}));
    assert(!f.app.musical_preset_dirty(Kind::project));
    change(0, 1, FatStatus::loaded);
    assert((address(0) == Address{0, 2}));
    f.start_load(Kind::project, 0, 1);
    f.run(FatStatus::loaded);
    assert((address(0) == Address{1, 5} && address(1) == Address{0, 1}));

    f.await([&] { return std::strcmp(Access::sound_name(f.app, 0), "Bank One") == 0; });
    // The browser opens at the restored address.
    panel.open("Program");
    assert(panel.shows(1, "P000 B001 S005"));
    f.await([&] { return panel.shows(2, "Bank One"); });
    assert(panel.shows(1, "P000 B001 S005 BASS"));
    panel.turn(2, 1);
    f.await([&] { return panel.contains("PUSH Save"); });
    panel.press(SLATE_CONTROL_PUSH);
    f.await([&] { return panel.contains("PUSH Overwrite"); });
    panel.press(SLATE_CONTROL_PUSH);
    f.step();
    f.run(FatStatus::saved);
    assert(std::strcmp(Access::sound_name(f.app, 0), "Bank One") == 0);
    // An edited sound holds the recall for confirmation, which names the bank.
    f.edit(0, level, -3);
    change(1, 4, FatStatus::confirmation);
    assert(panel.shows(1, "Bank 001  Slot 005"));
    panel.press(SLATE_CONTROL_MENU);

    // Out-of-range Program addresses are rejected at capture and candidate validation.
    preset::Candidate invalid{};
    assert(preset::initialize_candidate(invalid, Kind::project));
    assert(!preset::store_program_address(invalid, 0, {preset::bank_count, 1}));
    assert(!preset::store_program_address(invalid, 0, {0, 0}));
    assert(!preset::store_program_address(invalid, 0, {0, preset::slot_max + 1}));
    assert(preset::store_program_address(invalid, 0, {3, 12}));
    Address read_back{};
    assert(preset::read_program_address(invalid, 0, read_back));
    assert((read_back == Address{3, 12}));
}

// FM and WT share one claim: the other timbre refuses either and names the engines it can run.
SLATE_TEST(recall_refuses_a_second_bank_engine) {
    using Access = ApplicationRuntimeTestAccess;
    LivePresetFixture f;
    PresetPanel panel{f.app};
    const auto store = [&](uint16_t slot, EngineId engine) {
        preset::Candidate candidate{};
        assert(preset::initialize_candidate(candidate, Kind::program, engine));
        f.disk.install(Kind::program, slot, encode_fixture(candidate, Kind::program, slot), true);
    };
    store(1, EngineId::fm);
    store(2, EngineId::wavetable);
    store(3, EngineId::acid);
    f.start_load(Kind::program, 0, 1);
    f.run(FatStatus::loaded);
    for (const uint8_t slot : {uint8_t{1}, uint8_t{2}}) {
        feed_application_program(f.app, SLATE_MIDI_USB, 1, static_cast<uint8_t>(slot - 1));
        render_application_audio(f.app);
        f.run(FatStatus::engine_pair);
        assert(panel.contains("MIDI WT/FM IN USE"));
        assert(f.synthesis.bound_engine(0) == EngineId::fm &&
               f.synthesis.bound_engine(1) == EngineId::subtractive);
        assert((Access::program_address(f.app, 1) == preset::initial_program_address));
    }
    // An engine selection reports the same conflict; Kick pairs with every engine.
    const auto select = [&](uint8_t timbre, EngineId engine) {
        assert(Access::begin_engine_change(f.app, timbre, discrete(engine_choice(engine))) == FatStatus::pending);
        for (unsigned slice = 0; slice < 200 && Access::bank_edit_active(f.app); ++slice) {
            f.step();
            render_application_audio(f.app);
        }
        assert(!Access::bank_edit_active(f.app));
        return Access::bank_result(f.app);
    };
    assert(select(1, EngineId::wavetable) == FatStatus::engine_pair &&
           f.synthesis.bound_engine(1) == EngineId::subtractive);
    f.start_load(Kind::program, 1, 3);
    f.run(FatStatus::loaded);
    assert(f.synthesis.bound_engine(1) == EngineId::acid);
    assert(select(1, EngineId::kick) == FatStatus::loaded && f.synthesis.bound_engine(1) == EngineId::kick);
    assert(select(0, EngineId::kick) == FatStatus::loaded && f.synthesis.bound_engine(0) == EngineId::kick);
}

SLATE_TEST(bank_select_ownership_and_reset_hooks) {
    LivePresetFixture f;
    const auto set_config = [&](uint32_t parameter, int32_t value, uint8_t timbre = 0) {
        slate_parameter_value native{};
        native.discrete = value;
        assert(f.app.set_config_setting(timbre, parameter, native, fake.current_time_us++));
        render_application_audio(f.app);
    };
    const auto send_cc = [&](slate_midi_port port, uint8_t ch, uint8_t cc, uint8_t value) {
        feed_application_control(f.app, port, ch, cc, value);
        drain_application_edits(f.app);
    };

    // Initial state is unset.
    auto sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(!sel.msb_valid && !sel.lsb_valid && sel.msb == 0 && sel.lsb == 0);

    // CC32 without CC0 latches LSB with MSB defaulting to 0 (msb_valid == false).
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 9);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(!sel.msb_valid && sel.lsb_valid && sel.msb == 0 && sel.lsb == 9);

    // CC0 sets MSB and clears stale LSB; subsequent CC32 completes the pair.
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 2);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb_valid && !sel.lsb_valid && sel.msb == 2 && sel.lsb == 0);
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 37);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb_valid && sel.lsb_valid && sel.msb == 2 && sel.lsb == 37);

    // Per-port and per-channel isolation.
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 12);
    send_cc(SLATE_MIDI_USB, 1, SLATE_MIDI_CC_BANK_SELECT_MSB, 3);
    send_cc(SLATE_MIDI_USB, 1, SLATE_MIDI_CC_BANK_SELECT_LSB, 44);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb == 2 && sel.lsb == 37 && sel.msb_valid && sel.lsb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(sel.msb == 1 && sel.lsb == 12 && sel.msb_valid && sel.lsb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 1);
    assert(sel.msb == 3 && sel.lsb == 44 && sel.msb_valid && sel.lsb_valid);

    // CC121 (Reset All Controllers) preserves Bank Select per MIDI RP-015.
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_RESET_ALL_CONTROLLERS, 0);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb_valid && sel.lsb_valid && sel.msb == 2 && sel.lsb == 37);

    // Port capture reset clears only the reset port (immediately and after MIDI drain).
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(!sel.msb_valid && !sel.lsb_valid);
    drain_application_edits(f.app);
    render_application_audio(f.app);
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(!sel.msb_valid && !sel.lsb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb == 2 && sel.lsb == 37);

    // SYSTEM_RESET clears only that port.
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 5);
    feed_application_realtime_at(f.app, SLATE_MIDI_DIN, SLATE_MIDI_SYSTEM_RESET, fake.current_time_us++);
    drain_application_edits(f.app);
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(!sel.msb_valid && !sel.lsb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb == 2 && sel.lsb == 37);

    // Disabling Program RX group clears only that port.
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 6);
    set_config(SLATE_PARAMETER_MIDI_DIN_RX_GROUPS,
               static_cast<int32_t>(preset::midi_group_all & ~midi_group_bit(preset::MidiGroup::program)));
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(!sel.msb_valid && !sel.lsb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 0);
    assert(sel.msb == 2 && sel.lsb == 37);
    set_config(SLATE_PARAMETER_MIDI_DIN_RX_GROUPS, static_cast<int32_t>(preset::midi_group_all));

    // Disabling port RX master clears that port.
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 7);
    set_config(SLATE_PARAMETER_MIDI_DIN_RX, 0);
    sel = f.app.bank_selection(SLATE_MIDI_DIN, 0);
    assert(!sel.msb_valid && !sel.lsb_valid);
    set_config(SLATE_PARAMETER_MIDI_DIN_RX, 1);

    // Changing receive channel clears old and new channels on both ports without clearing untouched channels.
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_DIN, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 8);
    set_config(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 5, 0); // ch 0 -> ch 4
    assert(!f.app.bank_selection(SLATE_MIDI_USB, 0).msb_valid && !f.app.bank_selection(SLATE_MIDI_DIN, 0).msb_valid);
    sel = f.app.bank_selection(SLATE_MIDI_USB, 1);
    assert(sel.msb == 3 && sel.lsb == 44);
    set_config(SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL, 1, 0); // restore ch 0

    // Panic clears all selectors.
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 15);
    ApplicationRuntimeTestAccess::panic(f.app);
    assert(!f.app.bank_selection(SLATE_MIDI_USB, 0).msb_valid && !f.app.bank_selection(SLATE_MIDI_USB, 1).msb_valid);

    // Project save and Project load both clear all selectors.
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 1);
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 21);
    f.start_save(Kind::project, 0, 2);
    f.run(FatStatus::saved);
    assert(ApplicationRuntimeTestAccess::active_project(f.app) == 1);
    assert(!f.app.bank_selection(SLATE_MIDI_USB, 0).msb_valid && !f.app.bank_selection(SLATE_MIDI_USB, 0).lsb_valid);

    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_MSB, 2);
    send_cc(SLATE_MIDI_USB, 0, SLATE_MIDI_CC_BANK_SELECT_LSB, 22);
    f.start_load(Kind::project, 0, 2);
    f.run(FatStatus::loaded);
    assert(!f.app.bank_selection(SLATE_MIDI_USB, 0).msb_valid && !f.app.bank_selection(SLATE_MIDI_USB, 0).lsb_valid);
}

SLATE_TEST(preset_lifecycle_direct_contract) {
    using namespace slate;
    SynthesisRuntime synthesis{};
    assert(synthesis.initialize());
    Fat32 storage{};
    PresetStorageWorkspace storage_job{};
    WavetableResidency residency{};
    PresetOperation operation{};
    PublicMidi public_midi{};
    PresetFinishContext finish_ctx{
        synthesis, storage, storage_job, residency, operation, public_midi, 0, false
    };

    preset::Candidate presets_candidate{};

    PresetLifecycle presets{presets_candidate};
    assert(presets.initialize(synthesis, 1000u));
    assert(presets.startup_active() && presets.active());
    assert(presets.queued_recalls() == 0 && presets.staged_acid_payloads() == 0);
    assert((presets.program_address(0) == preset::initial_program_address));
    assert(!presets.musical_dirty(synthesis, preset::Kind::program, 0));
    assert(!presets.musical_dirty(synthesis, preset::Kind::project));

    presets.retire_startup(finish_ctx, FatStatus::stale);
    assert(!presets.startup_active() && !presets.active() && presets.result() == FatStatus::stale);

    slate_parameter_value startup_slot{};
    startup_slot.discrete = 3;
    assert(presets.config_setting(0, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, startup_slot, true));
    slate_parameter_value read_slot{};
    assert(presets.config_setting(0, SLATE_PARAMETER_PRESET_STARTUP_PROJECT, read_slot, false));
    assert(read_slot.discrete == 3);

    preset::ProgramName stored_name{"CustomPatch"};
    const auto& resolved = presets.panel_save_name(true, preset::initial_program_address, stored_name, 0);
    assert(std::strcmp(resolved.text, presets.sound_name(0).text) == 0);
}
}  // namespace
