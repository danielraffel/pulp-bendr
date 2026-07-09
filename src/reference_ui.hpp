#pragma once

// Bendr's native GPU editor, painted in Pulp's "Ink & Signal" design language.
//
// The theme is applied once at the root. `View::resolve_color` walks up the
// parent chain, so every child — stock widget or custom — picks up the same
// palette without per-widget wiring, and swapping the preset (or the
// light/dark appearance) restyles the whole editor.
//
// Stock `pulp::view` widgets carry the chrome: Panel cards, Toggle switches,
// and a ToggleButton for freeze. The XY pad and the spectrum are painted here
// because no stock widget models a semitone grid or a log-frequency magnitude
// plot.
//
// Fonts: Inter for UI text, JetBrains Mono for numeric readouts. The design
// language names Jost for display type, but no Jost binary ships with Pulp, so
// the bundled faces stand in.
//
// Mouse-event convention: the plugin host delivers a press as
// `on_mouse_event(press)` followed by `on_mouse_down`, and a release as
// `on_mouse_up` followed by `on_mouse_event(release)`. A view that acts on both
// would process every gesture twice. Like the stock widgets, the views here
// drive interaction from `on_mouse_down` / `on_mouse_drag` / `on_mouse_up`, and
// override `on_mouse_event` only for the wheel, which those three cannot carry.
// Right-click is neither: it arrives via the `View::on_context_menu` callback.

#include "reference_processor.hpp"

#include <pulp/canvas/canvas.hpp>
#include <pulp/format/standalone_settings.hpp>
#include <pulp/state/midi_parameter_map.hpp>
#include <pulp/state/parameter_edit.hpp>
#include <pulp/state/store.hpp>
#include <pulp/view/caret.hpp>
#include <pulp/view/frame_clock.hpp>
#include <pulp/view/theme_presets.hpp>
#include <pulp/view/view.hpp>
#include <pulp/view/widgets.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bendr {

namespace cv = pulp::canvas;
namespace vw = pulp::view;

// Fallbacks mirror the Ink & Signal dark ramp, so a raw headless paint with no
// preset applied still renders as Bendr rather than as black-on-black.
namespace ink {
inline constexpr cv::Color bg = cv::Color::rgba8(0x16, 0x1A, 0x21);
inline constexpr cv::Color surface = cv::Color::rgba8(0x1E, 0x25, 0x30);
inline constexpr cv::Color elevated = cv::Color::rgba8(0x28, 0x30, 0x3C);
inline constexpr cv::Color border = cv::Color::rgba8(0x39, 0x41, 0x4A);
inline constexpr cv::Color teal = cv::Color::rgba8(0x16, 0xDA, 0xC2);
inline constexpr cv::Color amber = cv::Color::rgba8(0xF6, 0xB8, 0x47);
inline constexpr cv::Color leaf = cv::Color::rgba8(0x3F, 0xCF, 0x77);
inline constexpr cv::Color text = cv::Color::rgba8(0xF3, 0xF6, 0xF9);
inline constexpr cv::Color text_dim = cv::Color::rgba8(0x9A, 0xA5, 0xB1);
} // namespace ink

inline constexpr const char* kUiFont = "Inter";
inline constexpr const char* kMonoFont = "JetBrains Mono";

// Design-space height the UI scale is derived from.
inline constexpr float kDesignHeight = 560.0f;

// ── XyPad ───────────────────────────────────────────────────────────────────
// X = pitch, Y = formant. Semitone gridlines, a soft crosshair, and a glowing
// handle. Values are normalised 0..1; the owner maps them to semitones and
// brackets the drag in a host gesture.

class XyPad : public vw::View {
public:
    XyPad() { set_access_role(AccessRole::slider); }

    void set_xy(float x, float y) {
        x_ = std::clamp(x, 0.0f, 1.0f);
        y_ = std::clamp(y, 0.0f, 1.0f);
    }
    void set_ui_scale(float s) { s_ = s; }

    std::function<void(float, float)> on_change;
    std::function<void()> on_gesture_begin;
    std::function<void()> on_gesture_end;

    bool wants_mouse_input() const override { return true; }
    bool is_gesture_active() const override { return dragging_; }

    void on_mouse_down(vw::Point p) override {
        dragging_ = true;
        if (on_gesture_begin) on_gesture_begin();
        apply(p);
    }
    void on_mouse_drag(vw::Point p) override { if (dragging_) apply(p); }
    void on_mouse_up(vw::Point) override {
        if (!dragging_) return;
        dragging_ = false;
        if (on_gesture_end) on_gesture_end();
    }
    // Right-click arrives through View::on_context_menu, not as a MouseEvent:
    // the standalone host routes rightMouseDown: straight to that callback, and
    // the plugin host hardcodes the left button. A right-click handler written
    // against `MouseEvent::button == right` never fires on macOS.

    void paint(cv::Canvas& c) override {
        const float W = local_bounds().width, H = local_bounds().height;
        const float r = 12.0f * s_;

        c.set_fill_color(resolve_color("bg.surface", ink::surface));
        c.fill_rounded_rect(0, 0, W, H, r);

        // Clip to the rounded card so neither grid nor crosshair pokes a hard
        // square corner past the rounding.
        c.save();
        c.clip_rect(0, 0, W, H);

        // Gridlines at the tritones (±6 st) with a brighter centre axis. A line
        // every 3 semitones reads as noise behind the crosshair and handle.
        const cv::Color border = resolve_color("control.border", ink::border);
        cv::Color minor = border;
        minor.a = 0.40f;
        cv::Color axis = border;
        axis.a = 0.85f;
        c.set_line_width(1.0f);
        for (int st = -6; st <= 6; st += 6) {
            const float f = (static_cast<float>(st) + 12.0f) / 24.0f;
            const float x = f * W, y = (1.0f - f) * H;
            c.set_stroke_color(st == 0 ? axis : minor);
            c.stroke_line(x, r, x, H - r);
            c.stroke_line(r, y, W - r, y);
        }

        c.set_fill_color(resolve_color("text.secondary", ink::text_dim));
        c.set_font(kUiFont, 11.0f * s_);
        c.fill_text("pitch \xE2\x86\x92", 10.0f * s_, H - 10.0f * s_);
        c.fill_text("\xE2\x86\x91 formant", 10.0f * s_, 20.0f * s_);

        const cv::Color accent = resolve_color("accent.primary", ink::teal);
        const float bx = x_ * W, by = (1.0f - y_) * H;

        cv::Color cross = accent;
        cross.a = 0.24f;  // Color channels are floats in [0,1], not 0..255.
        c.set_stroke_color(cross);
        c.set_line_width(1.0f);
        c.stroke_line(0, by, W, by);
        c.stroke_line(bx, 0, bx, H);

        cv::Color glow = accent;
        glow.a = 0.18f;
        c.set_fill_color(glow);
        c.fill_circle(bx, by, 16.0f * s_);
        c.set_fill_color(accent);
        c.fill_circle(bx, by, 9.0f * s_);
        c.set_stroke_color(resolve_color("text.primary", ink::text));
        c.set_line_width(2.0f);
        c.stroke_circle(bx, by, 9.0f * s_);
        c.restore();
    }

private:
    void apply(vw::Point p) {
        const float W = std::max(1.0f, local_bounds().width);
        const float H = std::max(1.0f, local_bounds().height);
        const float fx = std::clamp(p.x / W, 0.0f, 1.0f);
        const float fy = std::clamp(1.0f - p.y / H, 0.0f, 1.0f);
        x_ = fx;
        y_ = fy;
        if (on_change) on_change(fx, fy);
    }

    float x_ = 0.5f, y_ = 0.5f, s_ = 1.0f;
    bool dragging_ = false;
};

// ── SpectrumDisplay ─────────────────────────────────────────────────────────
// Log-frequency magnitude plot of the wet signal, eased toward each newly
// published frame (fast rise to catch transients, slower fall) so the curve
// stays legible when frames arrive in bursts.

class SpectrumDisplay : public vw::View {
public:
    explicit SpectrumDisplay(SpectrumBus* bus) : bus_(bus) {}

    void set_ui_scale(float s) { s_ = s; }

    void paint(cv::Canvas& c) override {
        const float W = local_bounds().width, H = local_bounds().height;
        c.set_fill_color(resolve_color("bg.surface", ink::surface));
        c.fill_rounded_rect(0, 0, W, H, 8.0f * s_);

        c.set_fill_color(resolve_color("text.secondary", ink::text_dim));
        c.set_font(kUiFont, 11.0f * s_);
        c.fill_text("spectrum (log f)", 8.0f * s_, 16.0f * s_);

        constexpr int n = kSpectrumBins;
        const SpectrumFrame* frame = bus_ ? &bus_->read() : nullptr;
        for (int i = 0; i < n; ++i) {
            const float db = frame ? (*frame)[static_cast<size_t>(i)] : -120.0f;
            const float target = std::clamp((db + 90.0f) / 90.0f, 0.0f, 1.0f);
            float& v = display_[static_cast<size_t>(i)];
            v += (target > v ? 0.5f : 0.18f) * (target - v);
        }

        c.save();
        c.clip_rect(0, 0, W, H);
        const float base = H - 6.0f * s_, top = 24.0f * s_;
        const float x0 = 6.0f * s_, xspan = W - 12.0f * s_;
        // Map bin 1 to the left edge and bin n-1 to the right: log10(i)/log10(n-1).
        // Using log10(1+i)/log10(n) lands bin 1 an eighth of the way in, leaving a
        // gap the fill closes as a diagonal wedge off the baseline corner.
        const float inv_logn = 1.0f / std::log10(static_cast<float>(n - 1));

        std::array<cv::Canvas::Point2D, kSpectrumBins + 2> poly{};
        int pc = 0;
        for (int i = 1; i < n; ++i) {
            const float lf = std::log10(static_cast<float>(i)) * inv_logn;
            const float y = base - display_[static_cast<size_t>(i)] * (base - top);
            poly[static_cast<size_t>(pc++)] = {x0 + lf * xspan, y};
        }
        const int curve_pts = pc;
        poly[static_cast<size_t>(pc++)] = {x0 + xspan, base};
        poly[static_cast<size_t>(pc++)] = {x0, base};

        const cv::Color accent = resolve_color("accent.primary", ink::teal);
        cv::Color fill = accent;
        fill.a = 0.16f;
        c.set_fill_color(fill);
        c.fill_path(poly.data(), static_cast<size_t>(pc));
        c.set_stroke_color(accent);
        c.set_line_width(1.6f);
        c.stroke_path(poly.data(), static_cast<size_t>(curve_pts));
        c.restore();
    }

private:
    SpectrumBus* bus_ = nullptr;
    float s_ = 1.0f;
    std::array<float, kSpectrumBins> display_{};
};

// ── ValueField ──────────────────────────────────────────────────────────────
// A labelled numeric readout: vertical drag to scrub, wheel or the ‹ › zones to
// step, click to type a value.
//
// `accepts_text_input()` reports true only while a type-in is open. That is what
// the macOS plugin host gates `acceptsFirstResponder` on, so the editor takes
// the DAW's keyboard for exactly as long as the user is typing and hands it
// straight back — the host keeps its transport keys and Musical Typing the rest
// of the time. A widget that claims the input-focus slot without also reporting
// this never receives a keystroke in a DAW at all.

class ValueField : public vw::View {
public:
    ValueField(pulp::state::StateStore& store, pulp::state::ParamID id, std::string label,
               std::string unit, float lo, float hi, float step, int decimals)
        : store_(store), edit_(store), id_(id), label_(std::move(label)),
          unit_(std::move(unit)), lo_(lo), hi_(hi), step_(step), decimals_(decimals) {
        set_access_role(AccessRole::slider);
        set_focusable(true);
    }

    // Destroyed mid-type-in (editor closed while a field is open): drop the
    // frame-clock subscription, whose lambda captures `this`.
    ~ValueField() override { unsubscribe_caret_blink(); }

    void set_ui_scale(float s) { s_ = s; }
    bool editing() const { return editing_; }
    bool accepts_text_input() const override { return editing_; }
    bool wants_mouse_input() const override { return true; }
    bool is_gesture_active() const override { return dragging_; }

    void on_mouse_down(vw::Point p) override {
        if (editing_) commit();
        const float aw = arrow_w();
        if (p.x <= aw) { step(-1.0f); return; }
        if (p.x >= local_bounds().width - aw) { step(+1.0f); return; }
        dragging_ = true;
        moved_ = false;
        start_y_ = p.y;
        start_val_ = store_.get_value(id_);
        edit_.begin(id_);
    }
    void on_mouse_drag(vw::Point p) override {
        if (!dragging_) return;
        if (std::abs(p.y - start_y_) > 2.0f) moved_ = true;
        const float span = 160.0f * s_;
        const float dv = (start_y_ - p.y) / span * (hi_ - lo_);
        edit_.set(id_, std::clamp(start_val_ + dv, lo_, hi_));
    }
    void on_mouse_up(vw::Point) override {
        if (!dragging_) return;
        dragging_ = false;
        edit_.finish();
        if (!moved_) enter_typein();  // a click without a drag opens type-in
    }

    // Wheel only; press/drag/release are handled above.
    void on_mouse_event(const vw::MouseEvent& e) override {
        if (!e.is_wheel || e.scroll_delta_y == 0.0f) return;
        step(e.scroll_delta_y > 0.0f ? -1.0f : 1.0f);  // wheel-up increases
    }

    bool on_key_event(const vw::KeyEvent& e) override {
        if (!editing_ || !e.is_down) return false;
        if (e.key == vw::KeyCode::enter) { commit(); return true; }
        if (e.key == vw::KeyCode::escape) { cancel(); return true; }
        if (e.key == vw::KeyCode::backspace) {
            if (fresh_) { buf_.clear(); fresh_ = false; }
            else if (!buf_.empty()) buf_.pop_back();
            caret_.keep_solid();  // an edit holds the caret visible
            request_repaint();
            return true;
        }
        return false;
    }
    void on_text_input(const vw::TextInputEvent& e) override {
        if (!editing_) return;
        for (char ch : e.text) {
            const bool digit = ch >= '0' && ch <= '9';
            const bool dot = ch == '.' && buf_.find('.') == std::string::npos;
            const bool minus = ch == '-' && (fresh_ || buf_.empty());
            if (!(digit || dot || minus)) continue;
            if (fresh_) { buf_.clear(); fresh_ = false; }
            buf_.push_back(ch);
        }
        caret_.keep_solid();  // typing holds the caret visible
        request_repaint();
    }
    // The host took the keyboard back mid-type-in (a click on a host control or
    // another window): commit, exactly as a click-away inside the editor would.
    void on_focus_changed(bool gained) override {
        vw::View::on_focus_changed(gained);
        if (!gained && editing_) commit();
    }

    void paint(cv::Canvas& c) override {
        const float W = local_bounds().width, H = local_bounds().height;
        const float r = 6.0f * s_;
        const cv::Color accent = resolve_color("accent.primary", ink::teal);

        if (editing_) {
            cv::Color tint = accent;
            tint.a = 0.13f;
            c.set_fill_color(tint);
        } else {
            c.set_fill_color(resolve_color("bg.elevated", ink::elevated));
        }
        c.fill_rounded_rect(0, 0, W, H, r);
        c.set_stroke_color(editing_ ? accent : resolve_color("control.border", ink::border));
        c.set_line_width(editing_ ? 1.5f : 1.0f);
        c.stroke_rounded_rect(0, 0, W, H, r);

        const float aw = arrow_w();
        const float text_x = aw + 6.0f * s_;  // clear of the ‹ stepper zone

        c.set_fill_color(resolve_color("text.secondary", ink::text_dim));
        c.set_font(kUiFont, 9.5f * s_);
        c.fill_text(label_, text_x, 15.0f * s_);

        c.set_font(kUiFont, 13.0f * s_);
        c.fill_text("\xE2\x80\xB9", aw * 0.30f, H * 0.68f);
        c.fill_text("\xE2\x80\xBA", W - aw * 0.66f, H * 0.68f);

        const std::string text = display_text();

        const float font_size = 14.0f * s_;
        const float baseline = H - 9.0f * s_;
        c.set_font(kMonoFont, font_size);
        c.set_fill_color(resolve_color("text.primary", ink::text));
        c.fill_text(text, text_x, baseline);

        // The caret is drawn separately from the text, never concatenated into
        // it: a '_' inside the measured string would widen it and shove the
        // number sideways on every keystroke.
        if (editing_ && caret_.visible()) {
            vw::CaretMetrics m;
            m.x = text_x + c.measure_text(text);
            m.baseline = baseline;
            m.cell_top = baseline - font_size * 0.78f;  // ~ascent
            m.cell_height = font_size;
            m.advance = 0.0f;                    // the caret always sits past the last glyph
            m.nominal_advance = c.measure_text("0");  // mono digit, so any digit will do
            m.stroke = std::max(1.0f, 1.5f * s_);
            vw::paint_caret_over_text(c, caret_style_, m, accent,
                                      resolve_color("bg.elevated", ink::elevated), text, text_x);
        }
    }

    /// Caret appearance. Defaults to the process-wide style, which is `ibeam`.
    void set_caret_style(vw::CaretStyle style) { caret_style_ = style; request_repaint(); }
    void set_caret_blink(const vw::CaretBlinkConfig& config) { caret_.set_config(config); }

    /// Exactly the string `paint()` draws. The caret is never part of it.
    std::string display_text() const {
        if (editing_) return buf_;
        char buf[48];
        const float v = dragging_ ? edit_.display_value(id_, store_.get_value(id_))
                                  : store_.get_value(id_);
        std::snprintf(buf, sizeof buf, "%.*f%s%s", decimals_, static_cast<double>(v),
                      unit_.empty() ? "" : " ", unit_.c_str());
        return buf;
    }

    bool caret_visible_for_test() const { return editing_ && caret_.visible(); }
    bool caret_solid_for_test() const { return caret_.holding_solid(); }

private:
    float arrow_w() const { return std::min(20.0f * s_, local_bounds().width * 0.18f); }

    void step(float dir) {
        set_oneshot(std::clamp(store_.get_value(id_) + dir * step_, lo_, hi_));
    }
    void set_oneshot(float v) {
        pulp::state::ParameterEdit e(store_);
        e.begin(id_);
        e.set(id_, v);
        e.finish();
        request_repaint();
    }
    // The blink phase must advance with elapsed time, not once per painted
    // frame, or the caret blinks twice as fast on a 120 Hz display.
    void subscribe_caret_blink() {
        if (caret_sub_ >= 0) return;
        if (auto* fc = frame_clock()) {
            caret_clock_ = fc;
            caret_sub_ = fc->subscribe([this](float dt) {
                caret_.advance(dt);
                request_repaint();
                return true;
            });
        }
    }
    void unsubscribe_caret_blink() {
        if (caret_sub_ >= 0 && caret_clock_) caret_clock_->unsubscribe(caret_sub_);
        caret_sub_ = -1;
        caret_clock_ = nullptr;
    }

    void enter_typein() {
        editing_ = true;
        fresh_ = true;
        char b[32];
        std::snprintf(b, sizeof b, "%.*f", decimals_, static_cast<double>(store_.get_value(id_)));
        buf_ = b;
        caret_.reset();
        subscribe_caret_blink();
        claim_input_focus();
        request_repaint();
    }
    void commit() {
        if (!editing_) return;
        if (!buf_.empty() && buf_ != "-" && buf_ != ".")
            set_oneshot(std::clamp(static_cast<float>(std::atof(buf_.c_str())), lo_, hi_));
        end_typein();
    }
    void cancel() { end_typein(); }
    void end_typein() {
        editing_ = false;
        fresh_ = false;
        buf_.clear();
        unsubscribe_caret_blink();
        release_input_focus();  // hand the keyboard back to the host
        request_repaint();
    }

    pulp::state::StateStore& store_;
    pulp::state::ParameterEdit edit_;
    pulp::state::ParamID id_;
    std::string label_, unit_, buf_;
    float lo_, hi_, step_;
    int decimals_;
    float s_ = 1.0f;
    bool dragging_ = false, moved_ = false, editing_ = false, fresh_ = false;
    vw::CaretBlink caret_;
    vw::CaretStyle caret_style_ = vw::default_caret_style();
    int caret_sub_ = -1;
    vw::FrameClock* caret_clock_ = nullptr;
    float start_y_ = 0.0f, start_val_ = 0.0f;
};

// ── LatencyReadout ──────────────────────────────────────────────────────────
// Reports the processor's reported latency. A child rather than root-painted
// text: children paint after their parent, so anything the root draws beneath a
// Panel card is covered by it.

class LatencyReadout : public vw::View {
public:
    explicit LatencyReadout(const std::atomic<float>* src) : src_(src) {}
    void set_ui_scale(float s) { s_ = s; }

    void paint(cv::Canvas& c) override {
        const float ms = src_ ? src_->load(std::memory_order_relaxed) : 0.0f;
        c.set_fill_color(resolve_color("text.secondary", ink::text_dim));
        c.set_font(kUiFont, 9.5f * s_);
        c.fill_text("LATENCY", 0.0f, 15.0f * s_);

        char buf[32];
        std::snprintf(buf, sizeof buf, "%.1f ms", static_cast<double>(ms));
        c.set_fill_color(resolve_color("accent.success", ink::leaf));
        c.set_font(kMonoFont, 14.0f * s_);
        c.fill_text(buf, 0.0f, local_bounds().height - 9.0f * s_);
    }

private:
    const std::atomic<float>* src_ = nullptr;
    float s_ = 1.0f;
};

// ── ReferenceUi ─────────────────────────────────────────────────────────────

class ReferenceUi : public vw::View {
public:
    ReferenceUi(pulp::state::StateStore& store, SpectrumBus* spectrum,
                pulp::state::MidiParameterMap* midi_map,
                const std::atomic<float>* latency_ms = nullptr)
        : store_(store), midi_map_(midi_map), latency_ms_(latency_ms), pad_edit_(store) {
        // Ink & Signal, dark. Children resolve through the parent chain, so this
        // one call themes the whole editor.
        if (const auto* preset = vw::find_preset("ink-signal"))
            set_theme(vw::theme_from_preset(*preset, /*dark=*/true));

        // Live content (spectrum, a handle tracking host automation) → repaint
        // every frame. Prefer the GPU editor host; falls back to CPU when a
        // DAW's process cannot init Dawn/Skia.
        set_continuous_repaint(true);
        set_requires_gpu_host(true);
        // NOT focusable at the root: a focusable root claims the keyboard
        // input-focus slot on every click, holding the host window's first
        // responder and swallowing the DAW's keyboard routing. Focus is claimed
        // only by a ValueField while its type-in is open.

        build_children(spectrum);
    }

    void on_resized() override { layout(); }

    void paint(cv::Canvas& c) override {
        if (layout_dirty_) layout();
        sync_from_store();

        const float W = local_bounds().width, H = local_bounds().height;
        const float s = scale();

        c.set_fill_color(resolve_color("bg.primary", ink::bg));
        c.fill_rect(0, 0, W, H);

        paint_header(c, s);
        paint_settings_button(c, s);
        paint_learn_banner(c, s);

        request_repaint();
    }

    // The gear is painted by the root and sits outside every child, so a click
    // that reaches here is either the gear or dead space.
    bool wants_mouse_input() const override { return true; }
    void on_mouse_down(vw::Point p) override {
        learn_armed_ = false;
        if (pulp::format::standalone_settings_available(this) && in_rect(p, settings_btn_))
            pulp::format::open_standalone_settings(this);
    }

    // Test accessors (headless interaction verification).
    void layout_for_test() { layout(); }
    XyPad* pad_for_test() { return pad_; }
    vw::ToggleButton* freeze_for_test() { return freeze_; }
    ValueField* field_for_test(size_t i) { return i < fields_.size() ? fields_[i] : nullptr; }

private:
    static bool in_rect(vw::Point p, const vw::Rect& r) {
        return p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y && p.y <= r.y + r.height;
    }
    float scale() const { return std::max(0.5f, local_bounds().height / kDesignHeight); }

    void one_shot(pulp::state::ParamID id, float v) {
        pulp::state::ParameterEdit e(store_);
        e.begin(id);
        e.set(id, v);
        e.finish();
    }
    void arm_learn(pulp::state::ParamID id, const char* name) {
        if (!midi_map_) return;
        midi_map_->arm_learn(id);
        learn_armed_ = true;
        learn_seen_armed_ = false;
        learn_name_ = name;
    }

    vw::Toggle* add_toggle(pulp::state::ParamID id) {
        auto t = std::make_unique<vw::Toggle>();
        vw::Toggle* raw = t.get();
        // Seed without animation: a single headless paint never ticks the
        // animation clock, so an animated seed renders stuck in the off state.
        raw->set_on(store_.get_value(id) >= 0.5f, /*animate=*/false);
        raw->on_toggle = [this, id](bool on) { one_shot(id, on ? 1.0f : 0.0f); };
        add_child(std::move(t));
        return raw;
    }

    void build_children(SpectrumBus* spectrum) {
        auto card = [this]() {
            auto p = std::make_unique<vw::Panel>();
            p->set_background_token("bg.surface");
            p->set_border_token("control.border");
            // Cards are pure chrome — never intercept a click meant for a
            // control sitting on top of them.
            p->set_pointer_events(vw::View::PointerEvents::none);
            vw::Panel* raw = p.get();
            add_child(std::move(p));
            return raw;
        };
        right_card_ = card();
        bottom_card_ = card();

        auto pad = std::make_unique<XyPad>();
        pad_ = pad.get();
        pad_->on_gesture_begin = [this] { pad_edit_.begin({kPitch, kFormant}); };
        pad_->on_gesture_end = [this] { pad_edit_.finish(); };
        pad_->on_change = [this](float x, float y) {
            pad_edit_.set(kPitch, -12.0f + x * 24.0f);
            pad_edit_.set(kFormant, -12.0f + y * 24.0f);
        };
        pad_->on_context_menu = [this](vw::Point) { arm_learn(kPitch, "pitch (X)"); };
        add_child(std::move(pad));

        auto spec = std::make_unique<SpectrumDisplay>(spectrum);
        spectrum_ = spec.get();
        add_child(std::move(spec));

        auto field = [this](pulp::state::ParamID id, const char* label, const char* unit, float lo,
                            float hi, float step, int dec) {
            auto f = std::make_unique<ValueField>(store_, id, label, unit, lo, hi, step, dec);
            ValueField* raw = f.get();
            fields_.push_back(raw);
            add_child(std::move(f));
            return raw;
        };
        field(kPitch, "PITCH", "st", -12.0f, 12.0f, 0.5f, 2);
        field(kFormant, "FORMANT", "st", -12.0f, 12.0f, 0.5f, 2);
        field(kDelayMs, "TIME", "ms", 30.0f, 2000.0f, 10.0f, 0);
        field(kFeedback, "FEEDBACK", "%", 0.0f, 95.0f, 1.0f, 0);
        field(kMix, "MIX", "%", 0.0f, 100.0f, 1.0f, 0);

        link_ = add_toggle(kLink);
        preserve_ = add_toggle(kPreserve);
        midi_pitch_ = add_toggle(kMidiPitch);
        delay_ = add_toggle(kDelayOn);

        auto fz = std::make_unique<vw::ToggleButton>();
        freeze_ = fz.get();
        freeze_->set_label("FREEZE");
        freeze_->set_on(store_.get_value(kFreeze) >= 0.5f);
        freeze_->on_toggle = [this](bool on) { one_shot(kFreeze, on ? 1.0f : 0.0f); };
        freeze_->on_context_menu = [this](vw::Point) { arm_learn(kFreeze, "freeze"); };
        add_child(std::move(fz));

        // Captions and the latency readout are added last: children paint after
        // their parent and in insertion order, so these must come after the
        // Panel cards they sit on, or the cards paint over them.
        auto caption = [this](const char* t) {
            auto l = std::make_unique<vw::Label>(t);
            l->set_font_family(kUiFont);
            l->set_text_color(resolve_color("text.secondary", ink::text_dim));
            l->set_pointer_events(vw::View::PointerEvents::none);
            vw::Label* raw = l.get();
            add_child(std::move(l));
            return raw;
        };
        link_label_ = caption("LINK");
        preserve_label_ = caption("PRESERVE");
        midi_pitch_label_ = caption("MIDI PITCH");
        delay_label_ = caption("DELAY");

        auto lat = std::make_unique<LatencyReadout>(latency_ms_);
        latency_view_ = lat.get();
        latency_view_->set_pointer_events(vw::View::PointerEvents::none);
        add_child(std::move(lat));
    }

    // Absolute placement: Yoga reads left/top + preferred size for absolute
    // nodes, so the layout survives the host's full-subtree flex pass.
    static void place(vw::View* v, vw::Rect r) {
        v->set_bounds(r);
        v->set_position(vw::View::Position::absolute);
        v->set_left(r.x);
        v->set_top(r.y);
        v->flex().preferred_width = r.width;
        v->flex().preferred_height = r.height;
    }

    void layout() {
        const float W = local_bounds().width, H = local_bounds().height;
        const float s = scale();
        const float m = 18.0f * s, gap = 12.0f * s;
        const float header_h = 62.0f * s, bottom_h = 74.0f * s, spec_h = 104.0f * s;

        settings_btn_ = {W - m - 104.0f * s, 15.0f * s, 104.0f * s, 30.0f * s};

        const vw::Rect bottom{m, H - m - bottom_h, W - 2 * m, bottom_h};
        const vw::Rect spec{m, bottom.y - gap - spec_h, W - 2 * m, spec_h};
        const float main_top = header_h;
        const float main_h = std::max(80.0f * s, spec.y - gap - main_top);
        const float pad_size = std::min(main_h, (W - 2 * m) * 0.54f);

        const vw::Rect pad{m, main_top + (main_h - pad_size) * 0.5f, pad_size, pad_size};
        const float rx = pad.x + pad.width + gap;
        right_ = {rx, main_top, W - m - rx, main_h};

        place(right_card_, right_);
        place(bottom_card_, bottom);
        place(pad_, pad);
        place(spectrum_, spec);

        pad_->set_ui_scale(s);
        spectrum_->set_ui_scale(s);

        // Right column: two value fields, two switch rows, then FREEZE.
        const float px = right_.x + 12.0f * s, pw = right_.width - 24.0f * s;
        const float fh = 44.0f * s, th = 30.0f * s, fzh = 46.0f * s, sw = 42.0f * s;
        float y = right_.y + 14.0f * s;
        place(fields_[0], {px, y, pw, fh});
        y += fh + 8.0f * s;
        place(fields_[1], {px, y, pw, fh});
        y += fh + 12.0f * s;

        link_row_ = {px, y, pw, th};
        place(link_, {right_.x + right_.width - 12.0f * s - sw,
                      y + (th - 22.0f * s) * 0.5f, sw, 22.0f * s});
        place(link_label_, {px, y, pw - sw - 8.0f * s, th});
        y += th + 4.0f * s;
        preserve_row_ = {px, y, pw, th};
        place(preserve_, {right_.x + right_.width - 12.0f * s - sw,
                          y + (th - 22.0f * s) * 0.5f, sw, 22.0f * s});
        place(preserve_label_, {px, y, pw - sw - 8.0f * s, th});
        y += th + 4.0f * s;
        midi_pitch_row_ = {px, y, pw, th};
        place(midi_pitch_, {right_.x + right_.width - 12.0f * s - sw,
                            y + (th - 22.0f * s) * 0.5f, sw, 22.0f * s});
        place(midi_pitch_label_, {px, y, pw - sw - 8.0f * s, th});

        place(freeze_, {px, right_.y + right_.height - 14.0f * s - fzh, pw, fzh});
        freeze_->set_corner_radius(8.0f * s);
        freeze_->set_font_size(14.0f * s);

        // Bottom bar: delay switch + three value fields, latency on the right.
        const float bx = bottom.x + 12.0f * s;
        const float by = bottom.y + 24.0f * s;
        const float bfh = 40.0f * s;
        delay_row_ = {bx, bottom.y + 6.0f * s, 90.0f * s, 16.0f * s};
        place(delay_, {bx, by + (bfh - 22.0f * s) * 0.5f, sw, 22.0f * s});
        place(delay_label_, delay_row_);

        const float lat_w = 108.0f * s;
        const float fields_x0 = bx + sw + 14.0f * s;
        const float fields_x1 = bottom.x + bottom.width - 12.0f * s - lat_w - 10.0f * s;
        const float fw = std::max(40.0f * s, (fields_x1 - fields_x0 - 2 * 8.0f * s) / 3.0f);
        float fx = fields_x0;
        for (size_t i = 2; i <= 4; ++i) {
            place(fields_[i], {fx, by, fw, bfh});
            fx += fw + 8.0f * s;
        }
        lat_rect_ = {bottom.x + bottom.width - 12.0f * s - lat_w, by, lat_w, bfh};
        place(latency_view_, lat_rect_);
        latency_view_->set_ui_scale(s);

        const float cap = 11.0f * s;
        link_label_->set_font_size(cap);
        preserve_label_->set_font_size(cap);
        midi_pitch_label_->set_font_size(cap);
        delay_label_->set_font_size(cap);

        for (auto* f : fields_) f->set_ui_scale(s);
        layout_dirty_ = false;
    }

    // Mirror host automation into the widgets. Toggles are only touched when the
    // logical state actually differs, so an in-flight thumb animation from a
    // user click is never snapped back mid-flight.
    void sync_from_store() {
        const float p = pad_edit_.display_value(kPitch, store_.get_value(kPitch));
        const float f = pad_edit_.display_value(kFormant, store_.get_value(kFormant));
        pad_->set_xy((p + 12.0f) / 24.0f, (f + 12.0f) / 24.0f);

        auto sync = [](vw::Toggle* t, bool on) { if (t->is_on() != on) t->set_on(on); };
        sync(link_, store_.get_value(kLink) >= 0.5f);
        sync(preserve_, store_.get_value(kPreserve) >= 0.5f);
        sync(midi_pitch_, store_.get_value(kMidiPitch) >= 0.5f);
        sync(delay_, store_.get_value(kDelayOn) >= 0.5f);

        const bool frozen = store_.get_value(kFreeze) >= 0.5f;
        if (freeze_->is_on() != frozen) freeze_->set_on(frozen);

        const cv::Color accent = resolve_color("accent.warning", ink::amber);
        freeze_->set_on_background_color(accent);
        freeze_->set_on_text_color(resolve_color("bg.primary", ink::bg));
        freeze_->set_on_border_color(accent);
        freeze_->set_off_background_color(resolve_color("bg.elevated", ink::elevated));
        freeze_->set_off_text_color(resolve_color("text.primary", ink::text));
        freeze_->set_off_border_color(resolve_color("control.border", ink::border));
    }

    void paint_header(cv::Canvas& c, float s) {
        c.set_fill_color(resolve_color("accent.primary", ink::teal));
        c.fill_circle(25.0f * s, 30.0f * s, 5.0f * s);

        c.set_fill_color(resolve_color("text.primary", ink::text));
        c.set_font(kUiFont, 19.0f * s);
        c.fill_text("BENDR", 38.0f * s, 36.0f * s);

        c.set_fill_color(resolve_color("text.secondary", ink::text_dim));
        c.set_font(kUiFont, 11.5f * s);
        c.fill_text("pitch \xC2\xB7 formant \xC2\xB7 spectral freeze \xC2\xB7 pitched delay",
                    112.0f * s, 36.0f * s);
    }

    // Right-aligned gear on the title row. Standalone only — in a DAW the host
    // owns audio + MIDI routing, so there is nothing to open.
    void paint_settings_button(cv::Canvas& c, float s) {
        if (!pulp::format::standalone_settings_available(this)) return;
        const auto& b = settings_btn_;
        c.set_fill_color(resolve_color("bg.elevated", ink::elevated));
        c.fill_rounded_rect(b.x, b.y, b.width, b.height, 7.0f * s);
        c.set_stroke_color(resolve_color("control.border", ink::border));
        c.set_line_width(1.0f);
        c.stroke_rounded_rect(b.x, b.y, b.width, b.height, 7.0f * s);
        c.set_fill_color(resolve_color("text.primary", ink::text));
        c.set_font(kUiFont, 12.5f * s);
        c.fill_text("\xE2\x9A\x99 Settings", b.x + 15.0f * s, b.y + b.height * 0.66f);
    }

    void paint_learn_banner(cv::Canvas& c, float s) {
        if (learn_armed_ && midi_map_ && !midi_map_->learn_armed() && learn_seen_armed_)
            learn_armed_ = false;
        if (learn_armed_ && midi_map_ && midi_map_->learn_armed()) learn_seen_armed_ = true;
        if (!learn_armed_) return;

        const float W = local_bounds().width;
        const float bw = std::min(W - 40.0f * s, 360.0f * s), bh = 34.0f * s;
        const float bx = (W - bw) * 0.5f, by = 8.0f * s;
        c.set_fill_color(resolve_color("accent.warning", ink::amber));
        c.fill_rounded_rect(bx, by, bw, bh, 8.0f * s);
        c.set_fill_color(resolve_color("bg.primary", ink::bg));
        c.set_font(kUiFont, 13.0f * s);
        char line[96];
        std::snprintf(line, sizeof line, "MIDI LEARN: %s \xE2\x80\x94 move a CC", learn_name_);
        c.fill_text(line, bx + 14.0f * s, by + bh * 0.64f);
    }

    pulp::state::StateStore& store_;
    pulp::state::MidiParameterMap* midi_map_ = nullptr;
    const std::atomic<float>* latency_ms_ = nullptr;
    pulp::state::ParameterEdit pad_edit_;

    vw::Panel* right_card_ = nullptr;
    vw::Panel* bottom_card_ = nullptr;
    XyPad* pad_ = nullptr;
    SpectrumDisplay* spectrum_ = nullptr;
    std::vector<ValueField*> fields_;
    vw::Toggle* link_ = nullptr;
    vw::Toggle* preserve_ = nullptr;
    vw::Toggle* midi_pitch_ = nullptr;
    vw::Toggle* delay_ = nullptr;
    vw::ToggleButton* freeze_ = nullptr;
    vw::Label* link_label_ = nullptr;
    vw::Label* preserve_label_ = nullptr;
    vw::Label* midi_pitch_label_ = nullptr;
    vw::Label* delay_label_ = nullptr;
    LatencyReadout* latency_view_ = nullptr;

    vw::Rect right_{}, settings_btn_{}, lat_rect_{};
    vw::Rect link_row_{}, preserve_row_{}, midi_pitch_row_{}, delay_row_{};
    bool layout_dirty_ = true;
    bool learn_armed_ = false;
    bool learn_seen_armed_ = false;
    const char* learn_name_ = "";
};

} // namespace bendr
