// Headless capture of the Bendr editor.
//
//   bendr-ui-screenshot <out.png> [width] [height]
//
// The editor sets requires_gpu_host(), so capture goes through auto_select,
// which routes such views to the offscreen Dawn+Skia backend. A raster backend
// would render a view that never runs its GPU paint path.
//
// The spectrum is fed a synthetic frame rather than live audio: the capture
// needs a plausible curve, not a real render pass, and this keeps the tool free
// of the audio device and the process() plumbing.

#include "reference_processor.hpp"
#include "reference_ui.hpp"  // ReferenceUi / ValueField, to pose an open type-in

#include <pulp/view/screenshot.hpp>
#include <pulp/view/view.hpp>
#include <pulp/state/store.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    const std::string out = argc > 1 ? argv[1] : "bendr.png";
    const auto w = static_cast<std::uint32_t>(argc > 2 ? std::atoi(argv[2]) : 760);
    const auto h = static_cast<std::uint32_t>(argc > 3 ? std::atoi(argv[3]) : 560);

    pulp::state::StateStore store;
    bendr::ReferenceProcessor proc;
    proc.set_state_store(&store);
    proc.define_parameters(store);

    pulp::format::PrepareContext ctx;
    ctx.sample_rate = 48000.0;
    ctx.max_buffer_size = 512;
    proc.prepare(ctx);

    // A pose that shows the editor doing something: pitched up a fifth, formant
    // held slightly under, delay engaged.
    store.set_value(bendr::kPitch, 7.0f);
    store.set_value(bendr::kFormant, -2.0f);
    store.set_value(bendr::kPreserve, 1.0f);
    store.set_value(bendr::kDelayOn, 1.0f);
    store.set_value(bendr::kDelayMs, 350.0f);
    store.set_value(bendr::kFeedback, 40.0f);
    store.set_value(bendr::kMix, 65.0f);
    if (const char* f = std::getenv("BENDR_SHOT_FROZEN")) {
        (void)f;
        store.set_value(bendr::kFreeze, 1.0f);
        store.set_value(bendr::kLink, 1.0f);
    }

    // Synthetic spectrum: a tilted noise floor with a few partials.
    bendr::SpectrumFrame frame{};
    for (int i = 0; i < bendr::kSpectrumBins; ++i) {
        const float f = static_cast<float>(i) / bendr::kSpectrumBins;
        float db = -86.0f + 14.0f * std::exp(-9.0f * f);
        for (int p = 1; p <= 7; ++p) {
            const float centre = 0.019f * static_cast<float>(p);
            const float d = (f - centre) / 0.005f;
            db += (52.0f / std::sqrt(static_cast<float>(p))) * std::exp(-d * d);
        }
        frame[static_cast<size_t>(i)] = db;
    }
    proc.spectrum_bus().write(frame);

    auto view = proc.create_view();
    if (!view) {
        std::fprintf(stderr, "bendr: create_view() returned null\n");
        return 1;
    }
    view->set_bounds({0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)});

    // BENDR_SHOT_CARET=<index> opens that field's type-in so the caret is in
    // frame. A caret is only painted while its field is being edited, so an
    // ordinary capture can never show one.
    if (const char* c = std::getenv("BENDR_SHOT_CARET")) {
        auto* ui = static_cast<bendr::ReferenceUi*>(view.get());
        ui->layout_for_test();
        if (auto* field = ui->field_for_test(static_cast<size_t>(std::atoi(c)))) {
            const auto b = field->local_bounds();
            const pulp::view::Point mid{b.width * 0.5f, b.height * 0.5f};
            field->on_mouse_down(mid);
            field->on_mouse_up(mid);  // a click without a drag opens the type-in
        }
    }

    // The spectrum easing converges over successive paints; a single frame would
    // capture the curve a fifth of the way up from silence.
    for (int i = 0; i < 24; ++i)
        (void)pulp::view::render_to_png(*view, w, h, 1.0f,
                                        pulp::view::ScreenshotBackend::auto_select);

    if (!pulp::view::render_to_file(*view, w, h, out, 2.0f,
                                    pulp::view::ScreenshotBackend::auto_select)) {
        std::fprintf(stderr, "bendr: render_to_file failed (no screenshot provider?)\n");
        return 1;
    }
    std::printf("wrote %s (%ux%u @2x)\n", out.c_str(), w, h);
    return 0;
}
