// Controller integration checks against App and the real homebrew-ui widgets.
// Link with the host application's objects except src/main.cpp. No GL context,
// catalog request, account login or media playback is required.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "home_ui.h"
#include "preview_fixture.h"
#include "tasks.h"
#include "core/input.hpp"
#include "ui/feedback.hpp"
#include "ui/components/text_field.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace {
bool require(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: test_home_ui APP_DIRECTORY FIXTURE_JSON\n");
        return 2;
    }
    char temporary[] = "/tmp/stremio-ui-check-XXXXXX";
    const char* data_dir = mkdtemp(temporary);
    if (!data_dir) return 2;
    std::fprintf(stderr, "UI checks: initialize offline App\n");
    App app;
    if (!app.init(argv[1], data_dir, true)) return 2;
    std::fprintf(stderr, "UI checks: form routing\n");
    HomeUi ui;
    hui::ui::Feedback feedback;
    int failures = 0;
    auto check = [&](bool condition, const char* message) { if (!require(condition, message)) ++failures; };
    auto send = [&](hui::Direction direction, hui::Action action = hui::Action::count) {
        hui::InputFrame input;
        input.connected = true;
        input.nav = direction;
        if (action != hui::Action::count) input.pressed = hui::action_bit(action);
        feedback.clear();
        ui.update(app, .016f);
        ui.handle(app, input, feedback);
        ui.update(app, .016f);
    };
    using D = hui::Direction;
    using A = hui::Action;
    check(app.settings().download_sort == 2, "Downloads defaults to most recently downloaded first");
    auto setting = [&](const std::string& id) {
        const auto it = std::find_if(app.s_rows.begin(), app.s_rows.end(),
                                    [&](const UiSetting& row) { return row.id == id; });
        check(it != app.s_rows.end(), ("setting ID exists: " + id).c_str());
        return it == app.s_rows.end() ? 0 : static_cast<int>(it - app.s_rows.begin());
    };

    check(load_preview_fixture(app, "settings", argv[2]), "load host settings fixture");
    app.s_sel = setting("reduced_motion"); // a typed toggle
    send(D::right);
    check(app.settings().reduced_motion && app.ui_reduced_motion, "toggle reaches persistent model once");
    send(D::left);
    send(D::left);
    check(!app.settings().reduced_motion && app.zone == "content", "left at toggle limit keeps focus in form");
    app.s_sel = setting("sound_volume"); // a typed slider
    const int volume = app.settings().sound_volume;
    send(D::right);
    check(app.settings().sound_volume == volume + 5, "slider advances by one configured step");
    check(app.zone == "content", "slider consumes horizontal movement");

    app.s_sel = setting("display_resolution");
    send(D::down);
    check(app.s_sel == setting("display_refresh"), "Video and Display follows visual section order after effect controls are removed");
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options.size() == 3, "display refresh retains its three HDMI policy choices");
    app.dd_sel = 2;
    send(D::none, A::confirm);
    check(app.settings().display_refresh == 2, "display refresh choice resolves the retained setting ID");
    send(D::down);
    check(app.s_sel == setting("hdr_output"), "Video and Display steps to HDR output");
    send(D::down);
    check(app.s_sel == setting("video_upscaler"), "Video and Display steps to GPU video upscaler");
    send(D::none, A::confirm);
    check(app.dd_visible, "Settings opens the shared layer editor");
    send(D::none, A::back);
    send(D::down);
    check(app.s_sel == setting("video_sharpening"), "Video and Display steps to video sharpening");
    send(D::down);
    check(app.s_sel == setting("video_deband"), "Video and Display steps to video debanding");
    send(D::down);
    check(app.s_sel == setting("video_aspect"), "Video and Display steps to video aspect");
    send(D::down);
    check(app.s_sel == setting("video_brightness"), "Video and Display steps to video brightness");
    send(D::down);
    check(app.s_sel == setting("video_contrast"), "Video and Display steps to video contrast");
    send(D::down);
    check(app.s_sel == setting("video_saturation"), "Video and Display steps to video saturation");
    send(D::down);
    check(app.s_sel == setting("video_gamma"), "Video and Display steps to video gamma");
    send(D::down);
    check(app.s_sel == setting("oled_dimmer_minutes"), "Video and Display steps to the OLED pause dimmer");
    send(D::none, A::confirm);
    send(D::down);
    send(D::none, A::confirm);
    check(app.settings().oled_dimmer_minutes == 5, "OLED pause dimmer selects 5 minutes");
    send(D::none, A::confirm);
    send(D::up);
    send(D::none, A::confirm);
    send(D::down);
    check(app.s_sel == setting("audio_languages"), "form headers cannot take focus between display and audio controls");
    send(D::down);
    check(app.s_sel == setting("audio_passthrough"), "audio controls preserve their visual order after removed setting IDs");
    send(D::right);
    check(app.settings().audio_passthrough, "Audio passthrough toggle resolves its stable source ID");
    send(D::left);
    check(!app.settings().audio_passthrough, "Audio passthrough returns to its safe default without affecting another row");

    app.s_sel = setting("reduced_motion");
    app.s_rows[setting("reduced_motion")].enabled = false;
    send(D::none, A::confirm);
    check(!app.settings().reduced_motion, "disabled form row refuses confirm without backend activation");
    app.s_rows[setting("reduced_motion")].enabled = true;

    std::fprintf(stderr, "UI checks: choice modal\n");
    app.s_sel = setting("ui_language"); // opens the real dropdown callback
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options.size() == 3, "language choice exposes Automatic, English and Italian");
    const int setting_focus = app.s_sel;
    send(D::down);
    check(app.dd_sel == 1 && app.s_sel == setting_focus, "modal owns navigation without moving underlying form");
    send(D::none, A::confirm);
    check(!app.dd_visible && app.settings().ui_language == "en", "modal commits actual choice and closes");

    std::fprintf(stderr, "UI checks: native torrent speed profile\n");
    app.s_sel = setting("torrent_speed_profile");
    check(app.settings().torrent_speed_profile == 2 && app.s_rows[app.s_sel].value == "Ultra fast",
          "new installations default to the maximum native torrent profile");
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options.size() == 3 && app.dd_sel == 2,
          "torrent profile opens three choices with the current Ultra fast selection");
    send(D::up);
    send(D::none, A::confirm);
    check(!app.dd_visible && app.settings().torrent_speed_profile == 1 &&
          app.s_rows[app.s_sel].value == "Fast", "profile choice reaches the live settings model");
    send(D::none, A::confirm);
    send(D::down);
    send(D::none, A::confirm);
    check(app.settings().torrent_speed_profile == 2 && app.s_rows[app.s_sel].value == "Ultra fast",
          "maximum profile can be restored without opening a keyboard");

    std::fprintf(stderr, "UI checks: UTF-8 keyboard\n");
    hui::ui::TextField query;
    query.set_text("città");
    check(query.move_caret(-1) && query.insert(" ") && query.text() == "citt à",
          "keyboard inserts before a multibyte character at the selected caret");
    check(query.backspace() && query.text() == "città" && query.move_caret(1) &&
              query.backspace() && query.text() == "citt",
          "keyboard deletes whole UTF-8 characters at the selected caret");
    send(D::none, A::north);
    check(app.view == "search" && app.input_visible_, "Search opens the controller keyboard");
    app.replace_input("città");
    send(D::none, A::west);
    check(app.input_value == "citt", "keyboard backspace removes a full UTF-8 code point");
    send(D::none, A::north);
    check(app.input_value == "citt ", "keyboard space shortcut reaches model");
    send(D::none, A::back);
    check(!app.input_visible_ && app.search_query.empty(), "keyboard cancel preserves the previous query");
    send(D::none, A::back);
    check(app.view == "settings", "Search Back returns to the originating Settings page");

    std::fprintf(stderr, "UI checks: focus transfer\n");
    app.s_sel = setting("reduced_motion");
    ui.update(app, .016f);
    hui::InputFrame lost;
    lost.pressed = hui::action_bit(A::confirm);
    lost.focus_lost = true;
    ui.handle(app, lost, feedback);
    check(!app.settings().reduced_motion, "system-owned input cannot activate background controls");

    check(load_preview_fixture(app, "library", argv[2]), "load populated grid fixture");
    send(D::right);
    check(app.lib_sel == 1, "grid and App agree on one horizontal move");
    send(D::down);
    check(app.lib_sel == 8, "library uses seven columns in model and presentation");
    send(D::left);
    send(D::up);
    check(app.lib_sel == 0, "grid returns to first poster deterministically");
    send(D::left);
    check(app.zone != "nav" && app.nav_sel == 2, "left boundary cannot focus or change the top sections");

    std::fprintf(stderr, "UI checks: directional top sections and Search page\n");
    check(load_preview_fixture(app, "home", argv[2]), "load home navigation fixture");
    send(D::none, A::menu);
    check(app.view == "home" && !app.input_visible_ && app.zone == "content",
          "Options on Home never opens Search or its keyboard");
    app.on_button(Btn::R3);
    check(app.view == "home" && !app.input_visible_, "R3 is not a second Search shortcut");
    send(D::up);
    check(app.zone == "nav" && app.nav_sel == 0, "Up from first shelf focuses the header");
    send(D::right);
    check(app.zone == "nav" && app.view == "home", "Right on header moves focus without changing pages");
    send(D::none, A::confirm);
    check(app.view == "search" && app.input_visible_, "Remote opens first Search from the header");
    send(D::none, A::back);
    send(D::up);
    send(D::right);
    send(D::none, A::confirm);
    check(app.view == "discover" && app.zone != "nav", "Select commits the focused section");
    check(load_preview_fixture(app, "home", argv[2]), "restore public shelf model");
    send(D::right);
    check(app.nav_sel == 0 && app.view == "home", "horizontal cover navigation cannot switch sections");
    send(D::none, A::page_next);
    check(app.nav_sel == 1 && app.view == "discover" && app.zone != "nav", "R1 opens Discover exactly once");
    send(D::none, A::page_next);
    check(app.nav_sel == 2 && app.view == "library", "R1 opens Library");
    send(D::none, A::page_next);
    check(app.nav_sel == 3 && app.view == "downloads", "R1 opens Downloads directly after Library");
    send(D::none, A::page_next);
    check(app.nav_sel == 4 && app.view == "settings", "R1 opens Settings with no Add-ons home tab");
    send(D::none, A::page_next);
    check(app.nav_sel == 4 && app.view == "settings", "last section stops at Settings");
    send(D::none, A::page_prev);
    send(D::none, A::page_prev);
    send(D::none, A::page_prev);
    send(D::none, A::page_prev);
    check(app.nav_sel == 0 && app.view == "home" && app.zone == "content", "L1 returns to Home content");
    send(D::none, A::north);
    check(app.view == "search" && app.input_visible_, "Triangle opens Search page and query keyboard");
    send(D::none, A::back);
    check(app.view == "search" && !app.input_visible_ && app.zone == "searchbox",
          "canceling query keeps the real Search page accessible");
    send(D::left);
    check(app.view == "home" && app.zone == "content", "leaving Search returns to Home without header focus");
    check(load_preview_fixture(app, "search", argv[2]), "load Search results fixture");
    send(D::up);
    check(app.zone == "searchbox" && !app.input_visible_, "Up from the first result focuses the Search field");
    send(D::down);
    check(app.zone == "content" && app.search_row == 0, "Down from the Search field restores result focus");
    send(D::up);
    send(D::none, A::confirm);
    check(app.input_visible_ && app.input_value == "Interstellar", "Confirm on the focused Search field edits the query");
    send(D::none, A::back);
    send(D::none, A::page_prev);
    check(app.view == "home" && app.section_index() == 0, "L1 from Search goes to Home");
    send(D::none, A::page_next);
    check(app.view == "search" && app.section_index() == 1 && app.search_query == "Interstellar" &&
          !app.search_rows.empty() && !app.input_visible_, "R1 returns to the existing Search results");
    send(D::none, A::page_next);
    check(app.view == "discover" && app.section_index() == 2, "R1 from Search goes to Discover");
    send(D::none, A::page_prev);
    check(app.view == "search" && app.search_query == "Interstellar", "L1 from Discover returns to Search");
    app.search_query.clear();

    std::fprintf(stderr, "UI checks: Downloads list and boundaries\n");
    check(load_preview_fixture(app, "downloads", argv[2]), "load mixed offline/active/paused download fixture");
    ui.snap(app);
    check(app.nav_sel == 3 && app.download_rows.size() == 6 && app.download_sel == 1,
          "Downloads fixture keeps separate rows and focuses the active video");
    check(app.download_rows[0].complete && app.download_rows[1].active && app.download_rows[2].paused,
          "download rows distinguish offline availability, progress and paused state");
    send(D::down);
    check(app.download_sel == 2 && app.view == "downloads", "Downloads moves to the next video once");
    send(D::up);
    check(app.download_sel == 1, "Downloads returns to its previous video");
    send(D::left);
    check(app.nav_sel == 3 && app.view == "downloads" && app.zone == "content",
          "Downloads cannot focus or change the header with the d-pad");
    check(load_preview_fixture(app, "downloads_last", argv[2]), "load last download fixture");
    send(D::down);
    check(app.download_sel == 5, "Downloads stops at the actual final video");
    check(load_preview_fixture(app, "downloads_empty", argv[2]), "load empty Downloads fixture");
    send(D::down);
    check(app.download_rows.empty() && app.download_sel == 0 && app.view == "downloads",
          "empty Downloads stays stable when navigating");
    send(D::none, A::page_prev);
    check(app.view == "library" && app.nav_sel == 2, "L1 leaves Downloads for Library");

    std::fprintf(stderr, "UI checks: Downloads trigger sorting and selection identity\n");
    check(load_preview_fixture(app, "downloads", argv[2]), "load Downloads before changing sort order");
    const std::vector<std::string> sort_titles{"zulu", "Èlite", "alpha", "BETA", "Àlba", "Omega"};
    const std::vector<int> sort_years{2010, 2015, 2020, 0, 2000, 2025};
    const std::vector<int64_t> sort_dates{1000, 6000, 3000, 5000, 2000, 4000};
    for (size_t i = 0; i < app.download_rows.size(); ++i) {
        app.download_rows[i].title = sort_titles[i];
        app.download_rows[i].release_year = sort_years[i];
        app.download_rows[i].downloaded_ms = sort_dates[i];
    }
    const auto unsorted_rows = app.download_rows;
    const std::string selected_download_id = app.download_rows[1].id;
    const std::string selected_group_id = app.download_groups[1].id;
    auto gallery_order = [&] {
        std::vector<std::string> ids;
        for (const auto& group : app.download_groups) ids.push_back(group.id);
        return ids;
    };
    auto expected_order = [&](std::initializer_list<int> indexes) {
        std::vector<std::string> ids;
        for (int index : indexes) ids.push_back(unsorted_rows[size_t(index)].id);
        return ids;
    };
    auto same_download_focus = [&] {
        return app.download_group_sel >= 0 && app.download_group_sel < int(app.download_groups.size()) &&
               app.download_sel >= 0 && app.download_sel < int(app.download_rows.size()) &&
               app.download_groups[size_t(app.download_group_sel)].id == selected_group_id &&
               app.download_rows[size_t(app.download_sel)].id == selected_download_id;
    };
    ui.snap(app);
    send(D::none, A::jump_next);
    check(app.settings().download_sort == 0 && gallery_order() == expected_order({4, 2, 3, 1, 5, 0}),
          "R2 wraps download date to title A-Z and folds Italian accents and case");
    check(same_download_focus() && app.download_group_sel == 3,
          "title sorting keeps the same selected download when its poster moves to another index");
    send(D::none, A::jump_next);
    check(app.settings().download_sort == 1 && gallery_order() == expected_order({5, 2, 1, 0, 4, 3}),
          "R2 selects release year descending with unknown years last");
    check(same_download_focus() && app.download_group_sel == 2,
          "year sorting preserves the selected title and its action target");
    send(D::none, A::jump_next);
    check(app.settings().download_sort == 2 && gallery_order() == expected_order({1, 3, 5, 2, 4, 0}),
          "R2 selects download date descending independently of the queue order");
    check(same_download_focus() && app.download_group_sel == 0 && app.nav_sel == 3 && app.view == "downloads",
          "trigger sorting keeps the selected video and stays on Downloads");
    send(D::none, A::jump_next);
    send(D::none, A::jump_prev);
    check(app.settings().download_sort == 2 && gallery_order() == expected_order({1, 3, 5, 2, 4, 0}) && same_download_focus(),
          "L2 wraps title back to download date without paging the cover selection");
    send(D::none, A::jump_prev);
    check(app.settings().download_sort == 1 && gallery_order() == expected_order({5, 2, 1, 0, 4, 3}) && same_download_focus(),
          "L2 moves back from download date to release year");
    send(D::none, A::jump_prev);
    check(app.settings().download_sort == 0 && gallery_order() == expected_order({4, 2, 3, 1, 5, 0}) && same_download_focus(),
          "L2 moves back from release year to title");
    check(std::equal(app.download_rows.begin(), app.download_rows.end(), unsorted_rows.begin(), unsorted_rows.end(),
          [](const UiDownload& after, const UiDownload& before) {
              return after.id == before.id && after.status == before.status && after.speed == before.speed &&
                     after.progress == before.progress && after.active == before.active && after.paused == before.paused &&
                     after.failed == before.failed && after.complete == before.complete;
          }), "sorting changes the gallery while retaining row order, queue states and torrent details");
    send(D::none, A::jump_prev);
    check(load_preview_fixture(app, "downloads_empty", argv[2]), "load empty Downloads for trigger sorting");
    send(D::none, A::jump_next);
    check(app.settings().download_sort == 0 && app.download_groups.empty() && app.download_sel == 0 && app.view == "downloads",
          "an empty Downloads page accepts one sort change without creating a selection");
    send(D::none, A::jump_prev);

    std::fprintf(stderr, "UI checks: grouped download coverflow and season inventory\n");
    check(load_preview_fixture(app, "downloads_series", argv[2]), "load grouped series gallery fixture");
    ui.snap(app);
    check(app.download_groups.size() == 6 && app.download_rows.size() == 9 &&
          app.download_groups[1].series && app.download_groups[1].rows.size() == 4,
          "one series poster represents every queued and offline episode");
    send(D::none, A::west);
    check(!app.download_series_id.empty() && !app.dd_visible && app.download_season == 1 &&
          app.download_episode_rows == std::vector<int>({6, 1}),
          "Square on a series opens its sorted inventory before any episode can be deleted");
    check(ui.wants_glass(), "episode inventory uses the floating glass panel");
    const int panel_sort = app.settings().download_sort;
    const int panel_selection = app.download_sel;
    const auto panel_group = app.download_series_id;
    send(D::none, A::jump_next);
    send(D::none, A::jump_prev);
    check(app.settings().download_sort == panel_sort && app.download_series_id == panel_group &&
          app.download_sel == panel_selection && app.download_season == 1 &&
          app.download_episode_rows == std::vector<int>({6, 1}),
          "L2/R2 inside the series panel preserve its season and episode selection without sorting the gallery");
    send(D::up);
    check(app.download_sel == 6, "episode list selects the earlier episode independently of queue insertion order");
    send(D::down);
    check(app.download_sel == 1, "episode list returns to the active download");
    send(D::none, A::page_next);
    check(app.download_season == 3 && app.download_episode_rows == std::vector<int>({8}) &&
          app.view == "downloads" && app.nav_sel == 3,
          "R1 skips empty seasons and keeps the queued episode accessible without changing main tabs");
    send(D::none, A::page_next);
    check(app.download_season == 3, "season bar stops at the actual last available season");
    send(D::none, A::page_prev);
    send(D::none, A::page_prev);
    check(app.download_season == 0 && app.download_episode_rows == std::vector<int>({7}),
          "L1 reaches saved specials through the same season bar");
    send(D::none, A::back);
    check(app.download_series_id.empty() && app.download_group_sel == 1 && app.download_sel == 1,
          "Circle collapses the series panel to its original poster and active download");
    check(ui.wants_glass(), "the outgoing episode panel remains drawable during its return fade");
    ui.snap(app);
    check(!ui.wants_glass(), "the return animation releases the glass pass after the episode panel disappears");
    send(D::none, A::page_prev);
    check(app.view == "library", "L1 changes main pages again after the episode panel closes");

    std::fprintf(stderr, "UI checks: language checklist and caption appearance\n");
    check(load_preview_fixture(app, "settings", argv[2]), "load settings for typed language picker");
    app.s_sel = setting("audio_languages");
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_multiselect && !app.input_visible_, "audio languages open a checklist, never keyboard");
    check(!app.dd_options.empty() && app.dd_options[0].lang == "ita", "language checklist exposes canonical flag metadata");
    const bool checked = app.dd_options[0].active;
    app.dd_sel = 0;
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options[0].active != checked, "Cross toggles one language and leaves checklist open");
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options[0].active == checked, "Cross can deselect and reselect independently");
    send(D::none, A::back);
    check(!app.dd_visible && !app.input_visible_, "Circle closes checklist without opening keyboard");
    app.s_sel = setting("subtitle_background_opacity");
    const int opacity = app.settings().sub_background_opacity;
    send(D::right);
    check(app.settings().sub_background_opacity == std::min(100, opacity + 5), "subtitle opacity slider reaches live shared appearance model");
    app.s_sel = setting("seeking");
    send(D::down);
    check(app.s_sel == setting("stream_cache_mode"), "collapsed Seeking skips its child settings");
    app.s_sel = setting("seeking");
    send(D::none, A::confirm);
    send(D::down);
    check(app.s_sel == setting("seek_seconds"), "expanded Seeking exposes its directional interval");
    send(D::down);
    check(app.s_sel == setting("shoulder_seek_seconds"), "expanded Seeking exposes its shoulder interval");
    const int directional_step = app.settings().seek_seconds;
    const int shoulder_step = app.settings().shoulder_seek_seconds;
    send(D::right);
    check(app.settings().shoulder_seek_seconds == std::min(300, shoulder_step + 5) &&
          app.settings().seek_seconds == directional_step, "shoulder seek slider is independent of directional seek");
    send(D::down);
    check(app.s_sel == setting("max_stick_seek_multiplier"), "expanded Seeking exposes its acceleration limit");
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_options.size() == 6 && app.dd_options.back().label == "32×",
          "seek multiplier picker includes 32×");
    send(D::none, A::back);
    app.s_sel = setting("subtitle_color");
    send(D::none, A::confirm);
    app.dd_sel = 1;
    send(D::none, A::confirm);
    check(app.settings().sub_color == "yellow", "subtitle color choice reaches shared preview/player settings");
    check(std::none_of(app.s_rows.begin(), app.s_rows.end(), [](const UiSetting& row) { return row.id == "add_addon"; }),
          "settings no longer offer manual Add add-on");

    std::fprintf(stderr, "UI checks: date components checklist\n");
    app.s_sel = setting("date_components");
    const int date_mask = app.settings().date_components;
    send(D::none, A::confirm);
    check(app.dd_visible && app.dd_multiselect && !app.input_visible_ && app.dd_options.size() == 4,
          "date components open four independent checkboxes, not the keyboard");
    check(std::all_of(app.dd_options.begin(), app.dd_options.end(), [](const UiMenuItem& item) { return item.lang.empty(); }),
          "date component choices have no language flags");
    app.dd_sel = 0;
    send(D::none, A::confirm);
    check(app.dd_visible && app.settings().date_components == (date_mask ^ 1),
          "date checkbox toggles exactly one component and keeps the sheet open");
    send(D::none, A::confirm);
    check(app.settings().date_components == date_mask, "date checkbox can restore the prior format components");
    send(D::none, A::back);
    check(!app.dd_visible && app.view == "settings", "Circle closes date checklist without leaving Settings");
    app.s_sel = setting("date_format");
    send(D::none, A::confirm);
    check(app.dd_visible && !app.dd_multiselect && app.dd_options.size() == 4, "date format opens an exclusive format choice");
    app.dd_sel = 2;
    send(D::none, A::confirm);
    check(!app.dd_visible && app.settings().date_format == "numeric", "date format commits numeric ordering through the real form");
    send(D::none, A::back);
    check(app.view == "home", "Back from Settings returns to Home");

    std::fprintf(stderr, "UI checks: playback bar and audio/subtitle shoulders\n");
    check(load_preview_fixture(app, "player", argv[2]), "load player control fixture");
    ui.snap(app);
    check(ui.wants_glass(), "visible playback bar requests blurred video background");
    send(D::up);
    check(!app.menu_visible, "Up never opens the audio/subtitle menu");
    const bool player_series = app.d_series;
    app.d_series = true;
    send(D::down);
    check(!app.dd_visible && !app.menu_visible, "Down focuses the transport without skipping");
    send(D::right);
    send(D::none, A::confirm);
    check(app.dd_visible, "Remote Select on Next episode opens confirmation");
    send(D::none, A::back);
    send(D::right);
    send(D::none, A::confirm);
    check(app.menu_visible, "Remote Select opens playback settings from the transport");
    app.m_audio_sel = 0;
    const int initial_tab = app.m_col;
    send(D::up);
    for (int tab = initial_tab; tab != 3; tab = (tab + 3) % 4) send(D::left);
    check(app.m_col == 3, "Remote can reach the Video tab from the settings tab bar");
    send(D::down);
    send(D::none, A::back);
    send(D::up);
    app.d_series = player_series;
    app.menu_visible = true;
    app.m_col = 0;
    send(D::none, A::page_next);
    check(app.m_col == 1 && app.menu_visible, "R1 selects subtitles without leaving the player menu");
    const int subtitle_tab_delay = app.settings().subtitle_offset_ms;
    send(D::right);
    check(app.m_col == 1 && app.settings().subtitle_offset_ms == subtitle_tab_delay + 250,
          "Subtitle delay is focused when entering the tab");
    send(D::left);
    app.m_sub_sel = 0;
    send(D::down);
    check(app.m_sub_sel == 0, "Down from delay enters the subtitle list at its current selection");
    send(D::up);
    send(D::right);
    check(app.m_col == 1 && app.settings().subtitle_offset_ms == subtitle_tab_delay + 250,
          "Up from the first subtitle returns to delay");
    send(D::left);
    send(D::none, A::jump_next);
    check(app.settings().subtitle_offset_ms == subtitle_tab_delay + 250, "R2 adjusts timing in Subtitles");
    send(D::none, A::jump_prev);
    send(D::none, A::page_next);
    check(app.m_col == 2 && app.menu_visible, "R1 cycles to Style tab (m_col == 2)");
    send(D::right);
    check(app.m_col == 2 && app.settings().sub_size == "sub-l", "Right in Style tab adjusts subtitle size without switching tabs");
    send(D::left);
    check(app.m_col == 2 && app.settings().sub_size == "sub-m", "Left in Style tab restores subtitle size without switching tabs");
    send(D::down);
    const int base_voff = app.settings().sub_vertical_offset;
    send(D::right);
    check(app.m_col == 2 && app.settings().sub_vertical_offset == base_voff + 10, "Right on Vertical position increases offset by 10px");
    send(D::left);
    check(app.m_col == 2 && app.settings().sub_vertical_offset == base_voff, "Left on Vertical position decreases offset by 10px");
    send(D::down);
    const int base_delay_ms = app.settings().subtitle_offset_ms;
    send(D::right);
    check(app.m_col == 2 && app.settings().subtitle_offset_ms == base_delay_ms + 250, "Right on Delay increases subtitle_offset_ms by 250ms");
    send(D::left);
    check(app.m_col == 2 && app.settings().subtitle_offset_ms == base_delay_ms, "Left on Delay restores subtitle_offset_ms");
    send(D::down);
    const int base_bg = app.settings().sub_background_opacity;
    send(D::right);
    check(app.m_col == 2 && app.settings().sub_background_opacity == base_bg + 5, "Right on Background opacity increases by 5%");
    send(D::left);
    check(app.m_col == 2 && app.settings().sub_background_opacity == base_bg, "Left on Background opacity restores value");
    send(D::none, A::page_next);
    check(app.m_col == 3 && app.menu_visible, "R1 cycles to Video tab (m_col == 3)");
    send(D::none, A::jump_next);
    check(app.settings().subtitle_offset_ms == subtitle_tab_delay, "R2 leaves subtitle timing unchanged in Video");
    send(D::none, A::confirm); // edit current stack
    check(app.dd_visible, "Video opens the shared layer editor");
    send(D::none, A::confirm); // add layer
    send(D::none, A::confirm); // General purpose
    send(D::none, A::confirm); // Lanczos
    check(app.settings().video_upscaler == "lanczos", "Layer picker saves Lanczos");
    send(D::down);
    send(D::none, A::confirm); // add another layer
    send(D::down);
    send(D::down);
    send(D::none, A::confirm); // Anime
    check(app.dd_options.size() == 7 && app.dd_options[0].description.find("input resolution") != std::string::npos &&
          app.dd_options[0].detail.find("Moderate") != std::string::npos &&
          app.dd_options.back().detail.find("Heavy") != std::string::npos,
          "Anime filter choices expose what Restore does and distinguish GPU cost");
    send(D::none, A::confirm); // Restore
    check(app.settings().video_upscaler == "lanczos,a4k_restore", "Layer picker appends in order");
    send(D::none, A::back);
    send(D::down);
    send(D::right);
    check(app.m_col == 3 && app.settings().video_sharpening == 10, "Right on Sharpening (CAS) increases by 10%");
    send(D::left);
    check(app.m_col == 3 && app.settings().video_sharpening == 0, "Left on Sharpening (CAS) restores 0%");
    send(D::down);
    send(D::right);
    check(app.w_video_compare && app.w_video_left == "off" && app.w_video_right == "lanczos,a4k_restore",
          "Comparison starts with independent left and right stacks");
    send(D::down);
    send(D::none, A::confirm); // left editor
    send(D::none, A::confirm); // add layer
    send(D::none, A::confirm); // General purpose
    send(D::none, A::confirm); // Lanczos
    check(app.w_video_left == "lanczos" && app.settings().video_upscaler == "lanczos,a4k_restore",
          "Editing the left comparison leaves the current stack alone");
    send(D::none, A::back);
    send(D::down);
    send(D::down);
    send(D::right);
    check(app.m_col == 3 && app.w_video_split_pct == 55, "Right on Split position increases to 55%");
    send(D::left);
    check(app.m_col == 3 && app.w_video_split_pct == 50, "Left on Split position restores 50%");
    send(D::down);
    send(D::none, A::confirm);
    check(app.settings().video_upscaler == "lanczos" && app.w_video_right == "lanczos,a4k_restore",
          "Save left copies just the left stack to the current setting");
    send(D::up);
    send(D::up);
    send(D::up);
    send(D::up);
    send(D::left);
    check(!app.w_video_compare, "Left on Split compare turns comparison off");
    send(D::down);
    send(D::right);
    check(app.m_col == 3 && app.settings().video_deband == "low", "Right on Debanding selects Low");
    send(D::left);
    check(app.m_col == 3 && app.settings().video_deband == "off", "Left on Debanding restores Off");
    send(D::down);
    send(D::right);
    check(app.m_col == 3 && app.settings().video_aspect == "fill", "Right on Aspect / Zoom selects Fill");
    send(D::left);
    check(app.m_col == 3 && app.settings().video_aspect == "fit", "Left on Aspect / Zoom restores Fit");
    send(D::down);
    send(D::right);
    check(app.m_col == 3 && app.settings().video_brightness == 5, "Right on Brightness increases by 5");
    send(D::left);
    check(app.m_col == 3 && app.settings().video_brightness == 0, "Left on Brightness restores 0");
    for (int i = 0; i < 4; ++i) send(D::down);
    const int base_audio_delay = app.settings().audio_delay_ms;
    send(D::right);
    check(app.m_col == 3 && app.settings().audio_delay_ms == base_audio_delay + 50, "Right on Audio delay adds 50 ms live without switching tabs");
    send(D::left);
    send(D::left);
    check(app.m_col == 3 && app.settings().audio_delay_ms == base_audio_delay - 50, "Left on Audio delay subtracts 50 ms");
    send(D::right);
    check(app.settings().audio_delay_ms == base_audio_delay && app.audio_delay_us() == int64_t(base_audio_delay) * 1000,
          "Audio delay returns to base and reaches the player in microseconds");
    check(app.settings().subtitle_offset_ms == base_delay_ms, "Audio delay never touches subtitle delay");
    send(D::none, A::page_next);
    check(app.m_col == 0 && app.menu_visible, "R1 wraps from Video tab back to Audio");
    send(D::none, A::page_prev);
    check(app.m_col == 3 && app.menu_visible, "L1 wraps from Audio back to Video tab");
    send(D::none, A::page_prev);
    check(app.m_col == 2 && app.menu_visible, "L1 steps from Video to Style tab");
    send(D::none, A::page_prev);
    check(app.m_col == 1 && app.menu_visible, "L1 steps from Style to Subtitles");
    send(D::none, A::page_prev);
    check(app.m_col == 0 && app.menu_visible, "L1 selects audio without leaving the player menu");
    send(D::none, A::back);
    check(!app.menu_visible, "Circle closes the player menu");
    app.w_paused = true;
    app.info_visible = true;
    send(D::none, A::back);
    check(app.watching() && !app.info_visible, "Circle on a visible bar hides controls without exiting playback");
    app.w_oled_dimmed = true;
    ui.snap(app);
    send(D::none, A::confirm);
    check(!app.w_oled_dimmed && app.watching() && app.w_paused && !app.info_visible,
          "the wake press on a dimmed OLED screen is consumed and does not unpause or reveal controls");
    app.set_video_setting("sleep_timer", 2);
    check(app.w_sleep_timer_mode == 2 && !app.w_sleep_status.empty(), "in-player sleep timer choice arms a 30 minute timer");
    app.set_video_setting("sleep_timer", 0);
    check(app.w_sleep_timer_mode == 0 && app.w_sleep_status.empty(), "sleep timer Off clears its badge");
    ui.snap(app);
    check(!ui.wants_glass(), "explicit hidden controls stay hidden while paused");
    app.w_buffering = true;
    ui.snap(app);
    check(!ui.wants_glass(), "buffering cannot force the hidden playback bar to reappear");
    send(D::down);
    check(app.watching() && app.info_visible && !app.menu_visible, "Down reveals controls without opening track menu");
    send(D::none, A::back);
    send(D::up);
    check(app.watching() && app.info_visible && !app.menu_visible, "Up also reveals controls without opening track menu");
    send(D::none, A::back);
    send(D::none, A::back);
    check(!app.watching(), "Circle exits only after the playback bar is already hidden");
    app.watching_ = false;
    app.watching_ = true;
    app.info_visible = false;
    app.w_duration = "24:00";
    app.w_chapters = {{0, 90, "OP"}, {90, 1440, "Episode"}};
    app.w_skip_label = "Skip Intro";
    app.w_skip_target = 90;
    ui.snap(app);
    check(ui.wants_glass(), "active skip prompt requests glass even when transport bar is hidden");
    app.menu_visible = true;
    ui.snap(app);
    check(ui.wants_glass(), "the track menu requests glass over playback");
    app.menu_visible = false;
    app.w_skip_label.clear();
    app.w_skip_target = -1;
    app.w_chapters.clear();
    app.watching_ = false;
    check(load_preview_fixture(app, "buffering", argv[2]), "load card-free playback buffering fixture");
    ui.snap(app);
    check(app.w_buffering && !app.info_visible && !ui.wants_glass(),
          "standalone buffering indicator never requests a glass card");
    app.watching_ = false;

    std::fprintf(stderr, "UI checks: continuous shelf focus\n");
    check(load_preview_fixture(app, "home", argv[2]), "load first-card shelf fixture");
    send(D::right);
    check(app.home_col == 1, "first shelf card advances to its actual neighbour");
    // The screenshot fixture supplies public rows, not App's private catalog
    // cache; a move rebuilds those rows. Restore the fixture for each input.
    check(load_preview_fixture(app, "home", argv[2]), "restore shelf model after catalog refresh");
    app.home_col = 1;
    send(D::left);
    check(app.home_col == 0 && app.zone == "content", "first card remains fully navigable");
    check(load_preview_fixture(app, "home_page2", argv[2]), "load middle-card shelf fixture");
    const int middle = app.home_col;
    send(D::right);
    check(app.home_col == middle + 1, "middle focus advances once without page-index translation");
    check(load_preview_fixture(app, "home_page2", argv[2]), "restore middle shelf model after catalog refresh");
    app.home_col = middle + 1;
    send(D::left);
    check(app.home_col == middle, "continuous shelf returns to its previous actual item");
    check(load_preview_fixture(app, "home_last", argv[2]), "load last-card shelf fixture");
    const int last = app.home_col;
    send(D::right);
    check(app.home_col == last && app.zone == "content", "last card stops at the true catalog boundary");
    send(D::left);
    check(app.home_col == last - 1, "last card can return to its adjacent predecessor");

    std::fprintf(stderr, "UI checks: repeated library notification events\n");
    const auto first_toast_revision = app.toast_revision;
    app.notify("Aggiunto alla libreria", 2.5);
    ui.update(app, .016f);
    check(app.toast_revision == first_toast_revision + 1, "first library action publishes a distinct notification event");
    app.notify("Aggiunto alla libreria", 2.5);
    ui.update(app, .016f);
    check(app.toast_revision == first_toast_revision + 2, "identical consecutive library message publishes another notification event");

    std::fprintf(stderr, "UI checks: complete provider information\n");
    check(load_preview_fixture(app, "streams", argv[2]), "load provider information fixture");
    ui.snap(app);
    const std::string raw_description = app.d_streams.front().desc;
    send(D::none, A::north);
    check(ui.wants_glass() && app.view == "detail", "provider information opens a presentation modal");
    send(D::down);
    check(app.d_stream_sel == 0, "source text scrolling cannot select another stream");
    send(D::none, A::back);
    ui.snap(app);
    check(!ui.wants_glass() && app.d_streams.front().desc == raw_description,
          "provider information closes and retains raw add-on metadata");

    std::fprintf(stderr, "UI checks: detail Library shortcut\n");
    check(load_preview_fixture(app, "streams", argv[2]), "load streams fixture for the Library shortcut");
    const int stream_before = app.d_stream_sel;
    send(D::none, A::west);
    check(app.view == "detail" && app.d_zone == "streams" && app.d_stream_sel == stream_before,
          "Square leaves the source selection in place");

    const std::string old_view = app.view;
    check(!load_preview_fixture(app, "unknown", argv[2]) && app.view == old_view,
          "invalid capture scenario cannot alter model");
    check(!load_preview_fixture(app, "home", "/missing/stremio-fixture.json"), "missing fixture fails visibly");
    std::fprintf(stderr, "UI checks: dedicated login page\n");
    check(load_preview_fixture(app, "login_error", argv[2]), "load failed login fixture");
    ui.snap(app);
    check(!ui.wants_glass(), "login is a full page and never blurs the underlying settings");
    const int previous_setting = app.s_sel;
    send(D::down);
    check(app.s_sel == previous_setting, "login owns input rather than moving background settings");
    // This test does not start g_tasks workers: retry queues the real action
    // but cannot execute an account request or contact any network service.
    const auto requests = g_tasks.pending();
    send(D::none, A::confirm);
    check(app.login_visible && app.login_state == App::LoginState::loading &&
          app.login_code.empty() && app.login_qr.empty() && g_tasks.pending() == requests + 1,
          "Cross requests a fresh link and clears the expired payload exactly once");
    send(D::none, A::confirm);
    check(g_tasks.pending() == requests + 1, "loading retry button cannot queue duplicate requests");
    send(D::none, A::back);
    check(app.wants_exit() && app.login_visible,
          "Circle without an account exits rather than exposing the catalog");
    g_tasks.stop(); // Discard the queued, deliberately unexecuted account request.
    app.watching_ = false;
    std::fprintf(stderr, "UI checks: shutdown\n");
    app.shutdown();
    std::error_code ignored;
    std::filesystem::remove_all(data_dir, ignored);
    if (failures) return 1;
    std::puts("PASS: native UI controller integration (typed form, checklist, subtitle appearance, glass player, card-free buffering, five shoulder sections, Downloads navigation, tracks, Search, continuous shelves, grid, source info, login retry/exit)");
    return 0;
}
