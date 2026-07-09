// Bendr editor contracts that only a host exercises, pinned headlessly.
//
// Each of these regressed silently at some point: the editor compiled, opened,
// and painted, while its type-in never saw a keystroke in a DAW, its latency
// readout showed a number unrelated to the processor, and its "caret" was an
// underscore character welded onto the measured string.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "reference_processor.hpp"
#include "reference_ui.hpp"

#include <pulp/state/store.hpp>

#include <memory>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace {

// Bring up the processor the way a host does, then its editor.
struct Fixture {
    pulp::state::StateStore store;
    bendr::ReferenceProcessor proc;
    std::unique_ptr<pulp::view::View> view;
    bendr::ReferenceUi* ui = nullptr;

    Fixture() {
        proc.set_state_store(&store);
        proc.define_parameters(store);
        pulp::format::PrepareContext ctx;
        ctx.sample_rate = 48000.0;
        ctx.max_buffer_size = 512;
        proc.prepare(ctx);

        view = proc.create_view();
        ui = static_cast<bendr::ReferenceUi*>(view.get());
        ui->set_bounds({0.0f, 0.0f, 760.0f, 560.0f});
        ui->layout_for_test();
    }

    // A click in the middle of the field, clear of the ‹ › stepper zones, which
    // is what opens the type-in (a click without a drag).
    static void click_center(bendr::ValueField& f) {
        const auto b = f.local_bounds();
        const pulp::view::Point p{b.width * 0.5f, b.height * 0.5f};
        f.on_mouse_down(p);
        f.on_mouse_up(p);
    }
};

}  // namespace

TEST_CASE("bendr field claims the keyboard only while its type-in is open", "[editor]") {
    Fixture f;
    auto* field = f.ui->field_for_test(0);
    REQUIRE(field != nullptr);

    // The macOS plugin host gates -acceptsFirstResponder on this. Reporting true
    // when no field is open would hold the DAW's keyboard and silence Logic's
    // Musical Typing; reporting false while typing means no keystroke arrives.
    REQUIRE_FALSE(field->editing());
    CHECK_FALSE(field->accepts_text_input());

    Fixture::click_center(*field);
    REQUIRE(field->editing());
    CHECK(field->accepts_text_input());

    // Escape closes it, handing the keyboard back.
    pulp::view::KeyEvent esc;
    esc.key = pulp::view::KeyCode::escape;
    esc.is_down = true;
    REQUIRE(field->on_key_event(esc));

    CHECK_FALSE(field->editing());
    CHECK_FALSE(field->accepts_text_input());
}

TEST_CASE("bendr never draws the caret as a character", "[editor][caret]") {
    Fixture f;
    auto* field = f.ui->field_for_test(0);
    REQUIRE(field != nullptr);

    // The old bug: paint() did snprintf("%s_", buf) so the caret was part of the
    // measured string, which both never blinked and shoved the number sideways
    // on every keystroke. The drawn text must never contain an underscore.
    CHECK_THAT(field->display_text(), !ContainsSubstring("_"));

    Fixture::click_center(*field);
    REQUIRE(field->editing());
    CHECK_THAT(field->display_text(), !ContainsSubstring("_"));

    pulp::view::TextInputEvent te;
    te.text = "5";
    field->on_text_input(te);
    CHECK_THAT(field->display_text(), ContainsSubstring("5"));
    CHECK_THAT(field->display_text(), !ContainsSubstring("_"));
}

TEST_CASE("bendr caret blinks only while editing, and typing holds it solid", "[editor][caret]") {
    Fixture f;
    auto* field = f.ui->field_for_test(0);
    REQUIRE(field != nullptr);

    // No caret on a field nobody is typing into.
    CHECK_FALSE(field->caret_visible_for_test());

    Fixture::click_center(*field);
    REQUIRE(field->editing());
    CHECK(field->caret_visible_for_test());

    // A keystroke restarts the solid hold, so the caret cannot blink dark while
    // the user is actively typing.
    pulp::view::TextInputEvent te;
    te.text = "7";
    field->on_text_input(te);
    CHECK(field->caret_solid_for_test());
    CHECK(field->caret_visible_for_test());

    // Backspace is an edit too.
    pulp::view::KeyEvent bs;
    bs.key = pulp::view::KeyCode::backspace;
    bs.is_down = true;
    REQUIRE(field->on_key_event(bs));
    CHECK(field->caret_solid_for_test());

    // Closing the type-in retires the caret.
    pulp::view::KeyEvent esc;
    esc.key = pulp::view::KeyCode::escape;
    esc.is_down = true;
    REQUIRE(field->on_key_event(esc));
    CHECK_FALSE(field->caret_visible_for_test());
}

TEST_CASE("bendr publishes the processor's real latency", "[editor]") {
    Fixture f;

    const float ms = f.proc.latency_ms().load(std::memory_order_relaxed);
    const int samples = f.proc.latency_samples();

    REQUIRE(samples > 0);
    CHECK_THAT(ms, WithinAbs(static_cast<float>(samples) / 48000.0f * 1000.0f, 1e-3));

    // Re-preparing at another rate must move the published value, which a
    // hardcoded constant would not.
    pulp::format::PrepareContext ctx;
    ctx.sample_rate = 96000.0;
    ctx.max_buffer_size = 512;
    f.proc.prepare(ctx);

    const float ms96 = f.proc.latency_ms().load(std::memory_order_relaxed);
    CHECK_THAT(ms96, WithinAbs(static_cast<float>(f.proc.latency_samples()) / 96000.0f * 1000.0f,
                               1e-3));
}
