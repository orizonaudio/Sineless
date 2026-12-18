// Showcase video: the real editor page in a real WKWebView, fed by the real engines, filmed one
// video frame at a time. A song's stems play through one instance per track; a script clicks
// through the main features while a drawn cursor, camera moves and captions frame them; each
// frame is composed with Core Graphics and encoded with the song's mix as the soundtrack. The
// titles and captions take the plugin's type (ui/src/fonts), colours (ui/src/tokens.css) and mark
// (ui/src/brand/mark.svg).
//
//   showcase --stems=DIR [--film=trailer|vertical] [--prefix=Hero] [--out=FILE] [--frames=N]
//
// The trailer is 16:9, 84 s, written to build/showcase/Sineless.mp4 unless --out names another
// file; the vertical cut, for phones, is 9:16, 28 s, written to "build/showcase/Sineless
// vertical.mp4".
//
// DIR holds the song exported from Live with "All Individual Tracks", 16 bars from bar 17 at
// 120 BPM and 48 kHz, rendered as a loop: "<prefix> <track>.wav" for each track the script names
// and "<prefix>.wav", the mix; and "<prefix> Sub Dry.wav", the Sub track exported again with its
// compressors off, for the before-and-after shot. The script's timings and measured positions
// (the cursors' cycle, the hat's hit, the Sub note's start) follow this song: new stems, or a page
// that moves the traces, need them measured again from a render.
//
// Time is stepped, not real: before each video frame the engines get exactly one frame of audio,
// and the frame is taken once the page has drawn it, so the video is smooth however slowly the
// frames are made. The window shows on screen while it runs (WebKit only draws visible pages);
// on a Retina display the editor is filmed at twice its size.

#include "BareView.h"
#include "editor/EditorCore.h"
#include "engine/Engine.h"
#include "engine/InstanceRegistry.h"
#include "engine/SettingJson.h"

#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#import <WebKit/WebKit.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <regex>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace orizon;

namespace {

constexpr double kRate = 48000.0;
constexpr double kTempo = 120.0;
constexpr int kFps = 60;
constexpr int kBlock = static_cast<int>(kRate) / kFps; // Audio per video frame.
constexpr double kPreroll = 2.0; // Seconds played before the first frame: one bar.
// The song starts at bar 17 of the set; the host's position counts from there.
constexpr double kSetStart = 32.0;

// The editor's size in CSS pixels: 16:9.
constexpr double kEditorWidth = 1280.0;
constexpr double kEditorHeight = 720.0;

// A film's frame: its size in video pixels, and the rectangle of it the page is filmed into.
struct Video
{
    int width = 0;
    int height = 0;
    CGRect viewport{};
    // Video pixels per CSS pixel of the page at zoom 1: the viewport's width holds the editor's.
    [[nodiscard]] double pageScale() const { return viewport.size.width / kEditorWidth; }
};

// One film: its frame, where its song starts, and the times of its frame loop. Its cues and
// captions follow its name in `run`.
struct Film
{
    std::string name;
    Video video;
    double seconds = 0;               // Its length.
    double songStart = 0;             // Where in the song the first frame falls, in seconds.
    double fadeIn = 0;                // The sound's fade-in, in seconds.
    const char* startMode = "single"; // The filmed window's display mode at the start.
    // The name over the first shot, dimming the page, and its baseline; none if from == to.
    double wordmarkFrom = 0;
    double wordmarkTo = 0;
    double wordmarkY = 0;
    // A dip to dark as the film turns to another window.
    double dipFrom = 0;
    double dipTo = 0;
    double pageArrives = 0; // The page fades in and settles from here.
    double pageLeaves = 0;  // The page gives way to the end card from here.
    bool pointer = true;    // Whether the pointer is drawn (its track moves the zoom anyway).
    bool popovers = true;   // Captions as popovers over the page, or as headlines above it.
    double pointerHides = 0;
    double endCard = 0; // The end card fades in from here, its name's baseline at endCardY.
    double endCardY = 0;
};

// The main trailer, 16:9: the page fills the frame, at 1.5 video pixels per CSS pixel. The song
// starts at 27.2 s: the bass plays the loop's first 16 seconds only, so it plays from 4.8 to
// 20.8 s of the film, under Multi and the span.
Film trailer()
{
    return {.name = "trailer",
            .video = {.width = 1920,
                      .height = 1080,
                      .viewport = {.origin = {.x = 0, .y = 0},
                                   .size = {.width = 1920, .height = 1080}}},
            .seconds = 84.0,
            .songStart = 27.2,
            .fadeIn = 1.0,
            .startMode = "single",
            .wordmarkFrom = 0.9,
            .wordmarkTo = 4.6,
            .wordmarkY = 560,
            .dipFrom = 57.6,
            .dipTo = 58.8,
            .pageArrives = 0.1,
            .pageLeaves = 77.0,
            .pointer = true,
            .popovers = true,
            .pointerHides = 57.2,
            .endCard = 77.6,
            .endCardY = 540};
}

// The vertical cut, 9:16, for phones: the window, small, under the name, then the camera moves in
// on its lanes. The page is filmed into a 1080 x 900 band across the frame's middle, y 540-1440,
// and the text stands above it from y 290, so all of it clears what the apps lay over the top 15 %
// and the bottom 25 % of the frame (Reap's guide; the apps publish none for organic posts). The
// song plays from its start, the bass under the first 16 seconds.
Film vertical()
{
    return {.name = "vertical",
            .video = {.width = 1080,
                      .height = 1920,
                      .viewport = {.origin = {.x = 0, .y = 540},
                                   .size = {.width = 1080, .height = 900}}},
            .seconds = 28.0,
            .songStart = 0.0,
            .fadeIn = 0.05, // The loop's first downbeat, with its attack.
            .startMode = "multi",
            .dipFrom = 16.0,
            .dipTo = 17.2,
            .pageArrives = -1.2, // In view from the first frame.
            .pageLeaves = 23.0,
            .pointer = false, // Its shots change in cuts; a pointer is too small on a phone.
            .popovers = false,
            .endCard = 23.6,
            .endCardY = 930};
}

struct Options
{
    std::string stems;
    std::string film = "trailer";
    std::string prefix = "Hero";
    std::string out; // By default, named after the film.
    int frames = -1; // Stop early, for trying out the script.
};

Options parse(std::span<const char* const> arguments)
{
    Options options;
    for (const char* const text : arguments.subspan(1)) {
        const std::string argument = text;
        const auto equals = argument.find('=');
        const std::string key = argument.substr(0, equals);
        const std::string value = equals == std::string::npos ? "" : argument.substr(equals + 1);
        if (key == "--stems") {
            options.stems = value;
        } else if (key == "--film") {
            options.film = value;
        } else if (key == "--prefix") {
            options.prefix = value;
        } else if (key == "--out") {
            options.out = value;
        } else if (key == "--frames") {
            options.frames = std::stoi(value);
        }
    }
    if (options.stems.empty()) {
        throw std::runtime_error("--stems=DIR is required: the song's tracks, exported from Live");
    }
    if (options.film != "trailer" && options.film != "vertical") {
        throw std::runtime_error("--film=" + options.film + " is not a film: trailer or vertical");
    }
    if (options.out.empty()) {
        options.out = options.film == "trailer" ? "build/showcase/Sineless.mp4"
                                                : "build/showcase/Sineless vertical.mp4";
    }
    return options;
}

// ---------------------------------------------------------------------------------------------
// The song.

struct Stereo
{
    std::vector<float> left;
    std::vector<float> right;
    [[nodiscard]] std::size_t size() const { return left.size(); }
};

Stereo load(const std::string& path)
{
    NSError* error = nil;
    AVAudioFile* file = [[AVAudioFile alloc] initForReading:[NSURL fileURLWithPath:@(path.c_str())]
                                               commonFormat:AVAudioPCMFormatFloat32
                                                interleaved:NO
                                                      error:&error];
    if (file == nil) {
        throw std::runtime_error("cannot read " + path);
    }
    if (file.processingFormat.sampleRate != kRate) {
        throw std::runtime_error(path + " is not at 48 kHz");
    }
    const auto frames = static_cast<AVAudioFrameCount>(file.length);
    AVAudioPCMBuffer* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:file.processingFormat
                                                             frameCapacity:frames];
    if (![file readIntoBuffer:buffer error:&error]) {
        throw std::runtime_error("cannot read " + path);
    }
    const float* left = buffer.floatChannelData[0];
    const float* right = buffer.format.channelCount > 1 ? buffer.floatChannelData[1] : left;
    return {.left = {left, left + buffer.frameLength},
            .right = {right, right + buffer.frameLength}};
}

// ---------------------------------------------------------------------------------------------
// Easing and keyframes.

double clamp01(double x)
{
    return std::clamp(x, 0.0, 1.0);
}
double smooth(double x) // Ease in and out.
{
    x = clamp01(x);
    return x < 0.5 ? 4 * x * x * x : 1 - std::pow(-2 * x + 2, 3) / 2;
}
double easeOut(double x)
{
    return 1 - std::pow(1 - clamp01(x), 3);
}
double lerp(double a, double b, double x)
{
    return a + (b - a) * x;
}
// 0 before `from`, rising to 1 over `rise`, falling back to 0 over `fall` before `to`.
double shown(double t, double from, double to, double rise = 0.35, double fall = 0.35)
{
    return std::min(smooth((t - from) / rise), smooth((to - t) / fall));
}

struct Point
{
    double x = 0.0;
    double y = 0.0;
};

// A value that moves between targets over set times, eased.
template <typename T> class Track
{
public:
    explicit Track(T initial) : from(initial), to(initial) {}
    void move(double now, T target, double duration)
    {
        from = at(now);
        to = target;
        start = now;
        length = duration;
    }
    [[nodiscard]] T at(double t) const
    {
        const double x = length <= 0.0 ? 1.0 : smooth((t - start) / length);
        return mix(from, to, x);
    }
    [[nodiscard]] T target() const { return to; }

private:
    static double mix(double a, double b, double x) { return lerp(a, b, x); }
    static Point mix(Point a, Point b, double x)
    {
        return {.x = lerp(a.x, b.x, x), .y = lerp(a.y, b.y, x)};
    }
    T from;
    T to;
    double start = 0.0;
    double length = 0.0;
};

// ---------------------------------------------------------------------------------------------
// The page.

void waitUntil(const std::function<bool()>& done, double timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        // Window server events too, or WebKit counts the page as hidden and stops drawing it.
        @autoreleasepool {
            NSEvent* event =
                [NSApp nextEventMatchingMask:NSEventMaskAny
                                   untilDate:[NSDate dateWithTimeIntervalSinceNow:0.001]
                                      inMode:NSDefaultRunLoopMode
                                     dequeue:YES];
            if (event != nil) {
                [NSApp sendEvent:event];
            }
        }
    }
}

std::string evaluate(WKWebView* webView, const std::string& script)
{
    std::string result;
    std::string* answer = &result;
    bool done = false;
    bool* finished = &done;
    [webView evaluateJavaScript:@(script.c_str())
              completionHandler:^(id value, NSError* error) {
                if (error != nil) {
                    std::fprintf(stderr, "script failed: %s\n  %s\n",
                                 error.localizedDescription.UTF8String, script.c_str());
                }
                if ([value isKindOfClass:[NSString class]]) {
                    *answer = static_cast<NSString*>(value).UTF8String;
                } else if ([value isKindOfClass:[NSNumber class]]) {
                    *answer = static_cast<NSNumber*>(value).stringValue.UTF8String;
                }
                *finished = true;
              }];
    waitUntil([&] { return done; }, 5.0);
    return result;
}

// Two animation frames, so whatever the last script changed has been drawn.
void settle(WKWebView* webView)
{
    bool done = false;
    bool* finished = &done;
    [webView callAsyncJavaScript:
                 @"await new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));"
        arguments:@{}
        inFrame:nil
        inContentWorld:WKContentWorld.pageWorld
        completionHandler:^(id, NSError*) {
          *finished = true;
        }];
    waitUntil([&] { return done; }, 2.0);
}

CGImageRef snapshot(WKWebView* webView)
{
    CGImageRef image = nullptr;
    CGImageRef* filmed = &image;
    bool done = false;
    bool* finished = &done;
    WKSnapshotConfiguration* configuration = [[WKSnapshotConfiguration alloc] init];
    configuration.afterScreenUpdates = YES;
    [webView takeSnapshotWithConfiguration:configuration
                         completionHandler:^(NSImage* taken, NSError* error) {
                           if (error != nil) {
                               std::fprintf(stderr, "snapshot failed: %s\n",
                                            error.localizedDescription.UTF8String);
                           }
                           if (taken != nil) {
                               *filmed = CGImageRetain([taken CGImageForProposedRect:nil
                                                                             context:nil
                                                                               hints:nil]);
                           }
                           *finished = true;
                         }];
    waitUntil([&] { return done; }, 5.0);
    return image;
}

// Helpers the script calls in the page: find controls by text, click them, and send the pointer
// and wheel events a user's mouse would. Coordinates are CSS pixels in the page.
const char* const kPageHelpers = R"JS(
window.showcase = {
  now: 0,
  find(selector, text) {
    const all = [...document.querySelectorAll(selector)];
    return text === undefined ? all[0]
      : all.find((node) => node.textContent.trim().toLowerCase().startsWith(text.toLowerCase()));
  },
  centre(selector, text) {
    const node = this.find(selector, text);
    if (!node) return "";
    const box = node.getBoundingClientRect();
    return JSON.stringify([box.left + box.width / 2, box.top + box.height / 2]);
  },
  box(selector) {
    const box = this.find(selector)?.getBoundingClientRect();
    return box ? JSON.stringify([box.left, box.top, box.width, box.height]) : "";
  },
  // Each helper that acts on a control answers "not found" when the page has none.
  click(selector, text) {
    const node = this.find(selector, text);
    if (!node) return "not found";
    node.click();
    return "";
  },
  // Types into a drag field as a user does: a double-click opens its box, Return commits.
  type(selector, text) {
    const host = this.find(selector);
    if (!host) return "not found";
    const field = host.querySelector(".drag-field") ?? host.firstElementChild;
    field?.dispatchEvent(new MouseEvent("dblclick", { bubbles: true }));
    const input = host.querySelector("input");
    if (!input) return "not found";
    input.value = text;
    input.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter", bubbles: true }));
    return "";
  },
  trace() { return document.getElementById("trace"); },
  hover(x, y) {
    this.trace().dispatchEvent(new PointerEvent("pointermove",
      { clientX: x, clientY: y, buttons: 0, bubbles: true }));
    return "";
  },
  leave() {
    document.getElementById("screen").dispatchEvent(new PointerEvent("pointerleave"));
    return "";
  },
  zoom(x, y, delta) {
    this.trace().dispatchEvent(new WheelEvent("wheel",
      { clientX: x, clientY: y, deltaY: delta, metaKey: true, bubbles: true, cancelable: true }));
    return "";
  },
  reset() {
    document.getElementById("screen").dispatchEvent(new MouseEvent("dblclick", { bubbles: true }));
    return "";
  },
  // A drag of a cursor line. The page captures the pointer, which a script's pointer cannot be;
  // the capture is skipped while the drag starts.
  grab(selector, x, y) {
    this.held = this.find(selector);
    if (!this.held) return "not found";
    const capture = Element.prototype.setPointerCapture;
    Element.prototype.setPointerCapture = () => {};
    this.held?.dispatchEvent(new PointerEvent("pointerdown",
      { clientX: x, clientY: y, buttons: 1, pointerId: 7, bubbles: true }));
    Element.prototype.setPointerCapture = capture;
    return "";
  },
  drag(x, y) {
    this.held?.dispatchEvent(new PointerEvent("pointermove",
      { clientX: x, clientY: y, buttons: 1, pointerId: 7, bubbles: true }));
    return "";
  },
  release(x, y) {
    this.held?.dispatchEvent(new PointerEvent("pointerup",
      { clientX: x, clientY: y, pointerId: 7, bubbles: true }));
    this.held = undefined;
    return "";
  },
};
// The page's clock follows the film, so readouts refresh as often as in real time.
performance.now = () => window.showcase.now;
""
)JS";

// ---------------------------------------------------------------------------------------------
// Drawing. The context is flipped so that y grows downwards, as in the page.

CGColorRef rgba(double r, double g, double b, double a)
{
    static CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    const std::array<CGFloat, 4> components{r, g, b, a};
    return CGColorCreate(space, components.data());
}

void fill(CGContextRef context, CGPathRef path, double r, double g, double b, double a)
{
    CGColorRef colour = rgba(r, g, b, a);
    CGContextSetFillColorWithColor(context, colour);
    CGContextAddPath(context, path);
    CGContextFillPath(context);
    CGColorRelease(colour);
}

// An image drawn upright into `rect` of the flipped context.
void drawImage(CGContextRef context, CGImageRef image, CGRect rect)
{
    CGContextSaveGState(context);
    CGContextTranslateCTM(context, rect.origin.x, rect.origin.y + rect.size.height);
    CGContextScaleCTM(context, 1, -1);
    CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
    CGContextDrawImage(context, CGRectMake(0, 0, rect.size.width, rect.size.height), image);
    CGContextRestoreGState(context);
}

// The type and colours of the plugin, read from its own files: Geist and Geist Mono, the ink and
// the grey ink, the popover's grey and the orange accent.
struct Colour
{
    double r, g, b;
};
// The website's surface grey, which lifts the paper towards the frame's centre; the website's
// tokens are not in this repository.
constexpr Colour kSurface{.r = 0x11 / 255.0, .g = 0x11 / 255.0, .b = 0x13 / 255.0};
// CSS pixels to pixels of the video, for sizes taken from the tokens: the trailer's page scale,
// in both films, so text reads at the same size on a phone held upright as on a landscape screen.
constexpr double kCss = 1.5;

// A file of the UI's sources, found from this file's own place in the repository.
std::filesystem::path uiFile(const std::filesystem::path& relative)
{
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "ui" /
           relative;
}

std::string readText(const std::filesystem::path& path)
{
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("cannot read " + path.string());
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

struct Palette
{
    Colour ink;
    Colour ink2;
    Colour popover;
    Colour accent;
};

// The plugin's colours, from ui/src/tokens.css; a token missing, or not a 6-digit hex colour,
// stops the tool naming it.
const Palette& palette()
{
    static const Palette kColours = [] {
        const std::filesystem::path path = uiFile("src/tokens.css");
        const std::string css = readText(path);
        const auto token = [&](const std::string& name) {
            const std::regex pattern(name + R"(:\s*#([0-9a-fA-F]{6})\s*;)");
            std::smatch found;
            if (!std::regex_search(css, found, pattern)) {
                throw std::runtime_error(path.string() + ": " + name +
                                         " is missing or not a 6-digit hex colour");
            }
            const auto value = std::stoul(found[1].str(), nullptr, 16);
            return Colour{.r = static_cast<double>((value >> 16U) & 0xFFU) / 255.0,
                          .g = static_cast<double>((value >> 8U) & 0xFFU) / 255.0,
                          .b = static_cast<double>(value & 0xFFU) / 255.0};
        };
        return Palette{.ink = token("--sl-ink"),
                       .ink2 = token("--sl-ink-2"),
                       .popover = token("--sl-popover"),
                       .accent = token("--sl-accent")};
    }();
    return kColours;
}

struct Text
{
    std::string text;
    double size = 48;
    double weight = 600; // Geist's weight axis: 400 to 600.
    double tracking = 0; // In em, as the tokens give it.
    bool mono = false;
    Colour colour = palette().ink;
    double a = 1;
};

// Geist and Geist Mono, from the UI's own font files, without installing them.
CTFontDescriptorRef fontDescriptor(bool mono)
{
    const auto load = [](const char* name) -> CTFontDescriptorRef {
        const std::filesystem::path path = uiFile(std::filesystem::path("src/fonts") / name);
        CFArrayRef found = CTFontManagerCreateFontDescriptorsFromURL(
            (__bridge CFURLRef)[NSURL fileURLWithPath:@(path.c_str())]);
        if (found == nullptr || CFArrayGetCount(found) == 0) {
            throw std::runtime_error("cannot read " + path.string());
        }
        auto* descriptor = (CTFontDescriptorRef)CFRetain(CFArrayGetValueAtIndex(found, 0));
        CFRelease(found);
        return descriptor;
    };
    static CTFontDescriptorRef sans = load("Geist.woff2");
    static CTFontDescriptorRef monospace = load("GeistMono.woff2");
    return mono ? monospace : sans;
}

CTLineRef makeLine(const Text& text)
{
    constexpr int kWeightAxis = 0x77676874; // 'wght'
    CTFontDescriptorRef weighted = CTFontDescriptorCreateCopyWithAttributes(
        fontDescriptor(text.mono),
        (__bridge CFDictionaryRef)
            @{(NSString*)kCTFontVariationAttribute : @{@(kWeightAxis) : @(text.weight)}});
    CTFontRef font = CTFontCreateWithFontDescriptor(weighted, text.size, nullptr);
    NSColor* colour = [NSColor colorWithSRGBRed:text.colour.r
                                          green:text.colour.g
                                           blue:text.colour.b
                                          alpha:text.a];
    NSDictionary* attributes = @{
        NSFontAttributeName : (__bridge NSFont*)font,
        NSForegroundColorAttributeName : colour,
        NSKernAttributeName : @(text.tracking * text.size),
    };
    NSAttributedString* string = [[NSAttributedString alloc] initWithString:@(text.text.c_str())
                                                                 attributes:attributes];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)string);
    CFRelease(font);
    CFRelease(weighted);
    return line;
}

double textWidth(const Text& text)
{
    CTLineRef line = makeLine(text);
    const double width = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
    CFRelease(line);
    return width;
}

// Starting at `x`, with its baseline at `y`.
void drawTextAt(CGContextRef context, const Text& text, double x, double y)
{
    CTLineRef line = makeLine(text);
    CGContextSaveGState(context);
    CGContextSetTextMatrix(context, CGAffineTransformMakeScale(1, -1));
    CGContextSetTextPosition(context, x, y);
    CTLineDraw(line, context);
    CGContextRestoreGState(context);
    CFRelease(line);
}

// Centred on `x`, with its baseline at `y`.
void drawText(CGContextRef context, const Text& text, double x, double y)
{
    // The tracking follows the last letter too; it is not part of the text's visible width.
    drawTextAt(context, text, x - (textWidth(text) - text.tracking * text.size) / 2, y);
}

// The paper: black, lifted towards the centre to the surface grey.
CGImageRef makeBackground(const Video& video)
{
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(
        nullptr, video.width, video.height, 8, 0, space,
        static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
    const std::array<CGFloat, 8> colours{kSurface.r, kSurface.g, kSurface.b, 1, 0, 0, 0, 1};
    const std::array<CGFloat, 2> stops{0, 1};
    CGGradientRef gradient =
        CGGradientCreateWithColorComponents(space, colours.data(), stops.data(), 2);
    const CGPoint centre = CGPointMake(video.width / 2.0, video.height * 0.5);
    CGContextDrawRadialGradient(context, gradient, centre, 0, centre, video.width * 0.6,
                                kCGGradientDrawsAfterEndLocation);
    CGImageRef image = CGBitmapContextCreateImage(context);
    CGGradientRelease(gradient);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    return image;
}

// The Orizon mark, from ui/src/brand/mark.svg, on its 64-unit square. Its path is read as the file
// writes it: moves and cubic curves in absolute coordinates, closed; any other command stops the
// tool naming it.
CGPathRef markPath()
{
    static CGPathRef path = [] {
        const std::filesystem::path file = uiFile("src/brand/mark.svg");
        const std::string svg = readText(file);
        std::smatch found;
        if (!std::regex_search(svg, found, std::regex(R"path( d="([^"]+)")path"))) {
            throw std::runtime_error(file.string() + ": no path");
        }
        const std::string d = found[1].str();
        CGMutablePathRef shape = CGPathCreateMutable();
        std::size_t at = 0;
        const auto skip = [&] {
            while (at < d.size() && (d[at] == ' ' || d[at] == ',')) {
                ++at;
            }
        };
        const auto number = [&] {
            skip();
            std::size_t used = 0;
            const double value = std::stod(d.substr(at), &used);
            at += used;
            return value;
        };
        char command = 0;
        for (skip(); at < d.size(); skip()) {
            if (std::isalpha(static_cast<unsigned char>(d[at])) != 0) {
                command = d[at++];
            }
            if (command == 'M') {
                const double x = number();
                CGPathMoveToPoint(shape, nullptr, x, number());
            } else if (command == 'C') {
                std::array<double, 6> c{};
                for (double& value : c) {
                    value = number();
                }
                CGPathAddCurveToPoint(shape, nullptr, c[0], c[1], c[2], c[3], c[4], c[5]);
            } else if (command == 'Z') {
                CGPathCloseSubpath(shape);
                command = 0; // A new subpath starts with its own move.
            } else {
                throw std::runtime_error(file.string() + ": path command '" +
                                         std::string(1, command == 0 ? d[at] : command) +
                                         "' is not read");
            }
        }
        return static_cast<CGPathRef>(shape);
    }();
    return path;
}

void drawCursor(CGContextRef context, Point at, double alpha, double press, bool held)
{
    if (alpha <= 0.0) {
        return;
    }
    CGContextSaveGState(context);
    CGContextSetAlpha(context, alpha);
    if (press > 0.0 || held) {
        // A click: a ring that grows and fades. A held button: a steady ring.
        CGColorRef ring = rgba(1, 1, 1, held ? 0.45 : 0.6 * (1 - press));
        CGContextSetStrokeColorWithColor(context, ring);
        CGContextSetLineWidth(context, 3);
        const double radius = held ? 16 : 12 + 30 * easeOut(press);
        CGContextStrokeEllipseInRect(
            context, CGRectMake(at.x - radius, at.y - radius, 2 * radius, 2 * radius));
        CGColorRelease(ring);
    }
    CGContextTranslateCTM(context, at.x, at.y);
    CGContextScaleCTM(context, 1.7, 1.7);
    CGMutablePathRef arrow = CGPathCreateMutable();
    const std::array<CGPoint, 7> points{{{.x = 0, .y = 0},
                                         {.x = 0, .y = 17},
                                         {.x = 4, .y = 13.2},
                                         {.x = 6.8, .y = 19.6},
                                         {.x = 9.6, .y = 18.4},
                                         {.x = 6.9, .y = 12.2},
                                         {.x = 12.2, .y = 12.2}}};
    CGPathAddLines(arrow, nullptr, points.data(), points.size());
    CGPathCloseSubpath(arrow);
    CGColorRef shadow = rgba(0, 0, 0, 0.5);
    CGContextSetShadowWithColor(context, CGSizeMake(0, 2), 4, shadow);
    fill(context, arrow, 0.05, 0.05, 0.05, 1);
    CGContextSetShadowWithColor(context, CGSizeZero, 0, nullptr);
    CGColorRelease(shadow);
    CGColorRef white = rgba(1, 1, 1, 1);
    CGContextSetStrokeColorWithColor(context, white);
    CGContextSetLineWidth(context, 1.3);
    CGContextSetLineJoin(context, kCGLineJoinRound);
    CGContextAddPath(context, arrow);
    CGContextStrokePath(context);
    CGColorRelease(white);
    CGPathRelease(arrow);
    CGContextRestoreGState(context);
}

enum class Place : std::uint8_t
{
    kTop,
    kBottom,
};

// A caption over the page, drawn as the plugin draws its popovers: the popover grey, its radius,
// a faint rim with a dark outer edge, and its drop. The grey is read from the tokens; the radius,
// rim, edge and drop are copies of --sl-radius-popover, --sl-popover-rim-edge, --sl-popover-edge
// and --sl-popover-drop. A headline in the ink, a line explaining it in
// the grey ink, rising in and fading out.
void drawCaption(CGContextRef context, const Video& video, const std::string& headline,
                 const std::string& detail, Place place, double visible)
{
    if (visible <= 0.0) {
        return;
    }
    const Text title{
        .text = headline, .size = 30 * kCss, .weight = 600, .tracking = -0.025, .a = visible};
    const Text line{.text = detail,
                    .size = 17 * kCss,
                    .weight = 400,
                    .tracking = -0.005,
                    .colour = palette().ink2,
                    .a = visible};
    const bool alone = detail.empty(); // A headline alone sits in a shorter panel.
    const double width = std::max(textWidth(title), alone ? 0.0 : textWidth(line)) + 40 * kCss;
    const double height = (alone ? 64 : 94) * kCss;
    const double top =
        (place == Place::kTop ? 64 : video.height - 170 - height) + 12 * (1 - visible);
    const CGRect panel = CGRectMake(video.width / 2.0 - width / 2, top, width, height);
    const double radius = 14 * kCss;
    CGPathRef shape = CGPathCreateWithRoundedRect(panel, radius, radius, nullptr);
    CGContextSaveGState(context);
    CGColorRef drop = rgba(0, 0, 0, 0.55 * visible);
    CGContextSetShadowWithColor(context, CGSizeMake(0, 16 * kCss), 40 * kCss, drop);
    fill(context, shape, palette().popover.r, palette().popover.g, palette().popover.b,
         0.97 * visible);
    CGContextSetShadowWithColor(context, CGSizeZero, 0, nullptr);
    CGColorRelease(drop);
    CGColorRef outer = rgba(0, 0, 0, 0.65 * visible);
    CGContextSetStrokeColorWithColor(context, outer);
    CGContextSetLineWidth(context, 2);
    CGContextAddPath(context, shape);
    CGContextStrokePath(context);
    CGColorRelease(outer);
    CGPathRef inner = CGPathCreateWithRoundedRect(CGRectInset(panel, 1.5, 1.5), radius - 1.5,
                                                  radius - 1.5, nullptr);
    CGColorRef rim = rgba(1, 1, 1, 0.05 * visible);
    CGContextSetStrokeColorWithColor(context, rim);
    CGContextSetLineWidth(context, 1.5);
    CGContextAddPath(context, inner);
    CGContextStrokePath(context);
    CGColorRelease(rim);
    CGPathRelease(inner);
    CGContextRestoreGState(context);
    CGPathRelease(shape);
    if (alone) {
        drawText(context, title, video.width / 2.0, top + 42 * kCss);
    } else {
        drawText(context, title, video.width / 2.0, top + 40 * kCss);
        drawText(context, line, video.width / 2.0, top + 70 * kCss);
    }
}

// The lockup as the plugin's toolbar shows it, at display size: the mark, then "Sineless" in
// Geist at the website's display-xl size and tracking. `line` sits below it in the grey ink, and
// `link`, if any, below that in Geist Mono in the accent.
void drawLockup(CGContextRef context, const Video& video, double alpha, double y,
                const std::string& line, const std::string& link = "", double size = 76)
{
    if (alpha <= 0.0) {
        return;
    }
    const Text word{
        .text = "Sineless", .size = size * kCss, .weight = 600, .tracking = -0.04, .a = alpha};
    const double markSize = word.size * 0.78;
    const double gap = word.size * 0.3;
    const double wordWidth = textWidth(word) - word.tracking * word.size;
    const double left = video.width / 2.0 - (markSize + gap + wordWidth) / 2;
    CGContextSaveGState(context);
    // The mark's square spans the letters' height: from the baseline to the cap height.
    CGContextTranslateCTM(context, left, y - markSize * 0.92);
    CGContextScaleCTM(context, markSize / 64.0, markSize / 64.0);
    fill(context, markPath(), palette().ink.r, palette().ink.g, palette().ink.b, alpha);
    CGContextRestoreGState(context);
    drawTextAt(context, word, left + markSize + gap, y);
    drawText(context,
             {.text = line,
              .size = 20 * kCss,
              .weight = 400,
              .tracking = -0.01,
              .colour = palette().ink2,
              .a = alpha},
             video.width / 2.0, y + 32 * kCss);
    if (!link.empty()) {
        drawText(context,
                 {.text = link,
                  .size = 16 * kCss,
                  .weight = 400,
                  .mono = true,
                  .colour = palette().accent,
                  .a = alpha},
                 video.width / 2.0, y + 74 * kCss);
    }
}

// The lines of `text` that fit `width`, broken between words.
std::vector<std::string> wrapped(const Text& text, double width)
{
    std::vector<std::string> lines;
    std::istringstream words(text.text);
    std::string word;
    std::string line;
    while (words >> word) {
        std::string longer = line;
        if (!longer.empty()) {
            longer += ' ';
        }
        longer += word;
        Text candidate = text;
        candidate.text = longer;
        if (!line.empty() && textWidth(candidate) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = longer;
        }
    }
    if (!line.empty()) {
        lines.push_back(line);
    }
    return lines;
}

// A caption as a headline above the page, without a panel: the headline in the ink at the
// popovers' title size, its line below in the grey ink, wrapped within the frame's sides less
// 10 % each, rising in and fading out. `y` is the headline's baseline.
void drawHeadline(CGContextRef context, const Video& video, const std::string& headline,
                  const std::string& detail, double y, double visible)
{
    if (visible <= 0.0) {
        return;
    }
    const double rise = 12 * (1 - visible);
    const Text title{
        .text = headline, .size = 30 * kCss, .weight = 600, .tracking = -0.025, .a = visible};
    drawText(context, title, video.width / 2.0, y + rise);
    const Text line{.text = detail,
                    .size = 17 * kCss,
                    .weight = 400,
                    .tracking = -0.005,
                    .colour = palette().ink2,
                    .a = visible};
    double baseline = y + rise + 31 * kCss;
    for (const std::string& text : wrapped(line, video.width * 0.8)) {
        Text part = line;
        part.text = text;
        drawText(context, part, video.width / 2.0, baseline);
        baseline += 22 * kCss;
    }
}

// The camera: how much the page is magnified and which point of it (CSS pixels) is centred in
// the viewport.
struct Camera
{
    double zoom = 1.0;
    Point focus{.x = kEditorWidth / 2, .y = kEditorHeight / 2};
};

// Along each axis where the viewport shows less than the page, the point is kept far enough from
// the page's edges that the page fills the viewport; where it shows more (a viewport taller than
// 16:9 at zoom 1, above and below the page), the page is centred.
Camera framed(Camera camera, const Video& video)
{
    const auto keep = [&](double& focus, double page, double shown) {
        const double half = shown / 2 / camera.zoom;
        focus = half < page / 2 ? std::clamp(focus, half, page - half) : page / 2;
    };
    keep(camera.focus.x, kEditorWidth, video.viewport.size.width / video.pageScale());
    keep(camera.focus.y, kEditorHeight, video.viewport.size.height / video.pageScale());
    return camera;
}

// Page coordinates to video coordinates; `settle` scales the page about the viewport's centre as
// it arrives.
Point toVideo(const Camera& camera, const Video& video, double settle, Point p)
{
    const double scale = video.pageScale() * camera.zoom * settle;
    return {.x = CGRectGetMidX(video.viewport) + (p.x - camera.focus.x) * scale,
            .y = CGRectGetMidY(video.viewport) + (p.y - camera.focus.y) * scale};
}

void drawPage(CGContextRef context, const Video& video, CGImageRef page, const Camera& camera,
              double settle, double opacity)
{
    if (page == nullptr || opacity <= 0.0) {
        return;
    }
    const Point origin = toVideo(camera, video, settle, {.x = 0, .y = 0});
    const double scale = video.pageScale() * camera.zoom * settle;
    CGContextSaveGState(context);
    CGContextClipToRect(context, video.viewport);
    CGContextSetAlpha(context, opacity);
    drawImage(context, page,
              CGRectMake(origin.x, origin.y, kEditorWidth * scale, kEditorHeight * scale));
    CGContextRestoreGState(context);
}

// ---------------------------------------------------------------------------------------------
// Encoding.

class Encoder
{
public:
    Encoder(const std::string& path, const Video& frame)
    {
        NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
        [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
        [[NSFileManager defaultManager] createDirectoryAtURL:[url URLByDeletingLastPathComponent]
                                 withIntermediateDirectories:YES
                                                  attributes:nil
                                                       error:nil];
        NSError* error = nil;
        writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&error];
        if (writer == nil) {
            throw std::runtime_error(error.localizedDescription.UTF8String);
        }
        NSDictionary* videoSettings = @{
            AVVideoCodecKey : AVVideoCodecTypeH264,
            AVVideoWidthKey : @(frame.width),
            AVVideoHeightKey : @(frame.height),
            AVVideoColorPropertiesKey : @{
                AVVideoColorPrimariesKey : AVVideoColorPrimaries_ITU_R_709_2,
                AVVideoTransferFunctionKey : AVVideoTransferFunction_ITU_R_709_2,
                AVVideoYCbCrMatrixKey : AVVideoYCbCrMatrix_ITU_R_709_2,
            },
            AVVideoCompressionPropertiesKey : @{
                AVVideoAverageBitRateKey : @(24'000'000),
                AVVideoProfileLevelKey : AVVideoProfileLevelH264HighAutoLevel,
                AVVideoExpectedSourceFrameRateKey : @(kFps),
                AVVideoMaxKeyFrameIntervalKey : @(kFps),
            },
        };
        video = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeVideo
                                               outputSettings:videoSettings];
        video.expectsMediaDataInRealTime = NO;
        adaptor = [[AVAssetWriterInputPixelBufferAdaptor alloc]
               initWithAssetWriterInput:video
            sourcePixelBufferAttributes:@{
                (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                (NSString*)kCVPixelBufferWidthKey : @(frame.width),
                (NSString*)kCVPixelBufferHeightKey : @(frame.height),
            }];
        AudioChannelLayout layout{};
        layout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
        audio = [[AVAssetWriterInput alloc]
            initWithMediaType:AVMediaTypeAudio
               outputSettings:@{
                   AVFormatIDKey : @(kAudioFormatMPEG4AAC),
                   AVSampleRateKey : @(kRate),
                   AVNumberOfChannelsKey : @2,
                   AVEncoderBitRateKey : @256000,
                   AVChannelLayoutKey : [NSData dataWithBytes:&layout length:sizeof(layout)],
               }];
        audio.expectsMediaDataInRealTime = NO;
        [writer addInput:video];
        [writer addInput:audio];
        [writer startWriting];
        [writer startSessionAtSourceTime:kCMTimeZero];
        AudioStreamBasicDescription format{.mSampleRate = kRate,
                                           .mFormatID = kAudioFormatLinearPCM,
                                           .mFormatFlags =
                                               kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                           .mBytesPerPacket = 8,
                                           .mFramesPerPacket = 1,
                                           .mBytesPerFrame = 8,
                                           .mChannelsPerFrame = 2,
                                           .mBitsPerChannel = 32,
                                           .mReserved = 0};
        CMAudioFormatDescriptionCreate(nullptr, &format, 0, nullptr, 0, nullptr, nullptr,
                                       &audioFormat);
    }
    ~Encoder() { CFRelease(audioFormat); }
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    // A buffer to draw frame `index` into; append() sends it.
    CVPixelBufferRef frame()
    {
        CVPixelBufferRef buffer = nullptr;
        CVPixelBufferPoolCreatePixelBuffer(nullptr, adaptor.pixelBufferPool, &buffer);
        return buffer;
    }

    // While the picture waits, `feed` is called to append more sound: the writer interleaves the
    // two and holds the picture back until the sound, which its encoder delays, is ahead of it.
    void append(CVPixelBufferRef buffer, int index, const std::function<bool()>& feed)
    {
        waitUntil(
            [&] {
                if (video.readyForMoreMediaData) {
                    return true;
                }
                if (audio.readyForMoreMediaData && !audioFinished && !feed()) {
                    [audio markAsFinished]; // No more sound: the picture need not wait for it.
                    audioFinished = true;
                }
                return false;
            },
            10.0);
        if (!video.readyForMoreMediaData || ![adaptor appendPixelBuffer:buffer
                                                   withPresentationTime:CMTimeMake(index, kFps)]) {
            CVPixelBufferRelease(buffer);
            throw std::runtime_error(
                std::string("video frame refused at ") + std::to_string(index) + " (audio ready " +
                std::to_string(audio.readyForMoreMediaData) + ", status " +
                std::to_string(writer.status) +
                "): " + (writer.error ? writer.error.description.UTF8String : "not ready"));
        }
        CVPixelBufferRelease(buffer);
    }

    // Interleaved stereo, starting at sample `start`.
    void appendAudio(const std::vector<float>& interleaved, std::int64_t start)
    {
        const std::size_t bytes = interleaved.size() * sizeof(float);
        CMBlockBufferRef block = nullptr;
        CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes, nullptr, nullptr, 0, bytes,
                                           kCMBlockBufferAssureMemoryNowFlag, &block);
        CMBlockBufferReplaceDataBytes(interleaved.data(), block, 0, bytes);
        CMSampleBufferRef sample = nullptr;
        CMAudioSampleBufferCreateReadyWithPacketDescriptions(
            nullptr, block, audioFormat, static_cast<CMItemCount>(interleaved.size() / 2),
            CMTimeMake(start, static_cast<int32_t>(kRate)), nullptr, &sample);
        if (sample == nullptr || !audio.readyForMoreMediaData ||
            ![audio appendSampleBuffer:sample]) {
            throw std::runtime_error(
                std::string("audio refused: ") +
                (writer.error ? writer.error.description.UTF8String : "not ready"));
        }
        CFRelease(sample);
        CFRelease(block);
    }

    void finish()
    {
        [video markAsFinished];
        if (!audioFinished) {
            [audio markAsFinished];
        }
        bool done = false;
        bool* finished = &done;
        [writer finishWritingWithCompletionHandler:^{
          *finished = true;
        }];
        waitUntil([&] { return done; }, 60.0);
        if (writer.status != AVAssetWriterStatusCompleted) {
            std::fprintf(stderr, "encoding failed: %s\n",
                         writer.error.localizedDescription.UTF8String);
        }
    }

private:
    AVAssetWriter* writer = nil;
    AVAssetWriterInput* video = nil;
    AVAssetWriterInput* audio = nil;
    AVAssetWriterInputPixelBufferAdaptor* adaptor = nil;
    CMAudioFormatDescriptionRef audioFormat = nullptr;
    bool audioFinished = false;
};

void set(engine::Engine& engine, protocol::SettingId id, const char* value)
{
    if (const auto parsed = engine::settingFromJson(id, nlohmann::json(value))) {
        engine.settings().set(id, *parsed);
    }
}

// ---------------------------------------------------------------------------------------------

int run(const Options& options)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        // Each video frame is the page's own snapshot, which holds no natively drawn traces: the
        // page draws them, and frames follow the stepped time rather than a display.
        orizon::editor::EditorCore::setNativeTraces(false);
        const Film film = options.film == "vertical" ? vertical() : trailer();
        const Video& video = film.video;

        // The tracks, in their colours in the set (the page's mock models the same song in the same
        // colours, ui/src/bridge/mock-song.ts). The first is the window filmed ("this track"); a
        // track not shown stays out of Multi until needed.
        struct Member
        {
            const char* name;
            std::uint32_t colour;
            bool shown;
        };
        const std::vector<Member> members = {
            {.name = "Kick", .colour = 0xFF3A34, .shown = true},
            {.name = "Bass", .colour = 0x5EFFE0, .shown = true},
            {.name = "Snare", .colour = 0xF39628, .shown = true},
            {.name = "Closed Hat", .colour = 0xFAF734, .shown = true},
            {.name = "Pluck", .colour = 0x83FF60, .shown = true},
            {.name = "Sub", .colour = 0x1CA1E4, .shown = false},
            {.name = "Clap", .colour = 0xE45805, .shown = false},
            {.name = "Open Hat", .colour = 0xF3F975, .shown = false},
            {.name = "Sweep Up", .colour = 0x9D9D9D, .shown = false},
            {.name = "Reverse Vocal", .colour = 0xC8C8C8, .shown = false},
        };
        // The plugin's type, colours and mark, read before anything is filmed, so a missing
        // file stops the tool at once.
        fontDescriptor(false);
        fontDescriptor(true);
        palette();
        markPath();
        // The mix sets the loop: 16 bars. Every stem is as long, or the tracks would drift off
        // the bar as the loop wraps, and a shorter one would be read past its end.
        const std::string base = options.stems + "/" + options.prefix;
        const Stereo mixdown = load(base + ".wav");
        const std::size_t songLength = mixdown.size();
        constexpr auto kLoopSamples = static_cast<std::size_t>(16 * 4 * 60 / kTempo * kRate);
        if (songLength != kLoopSamples) {
            throw std::runtime_error(base + ".wav is not 16 bars (" + std::to_string(kLoopSamples) +
                                     " samples)");
        }
        const auto loadStem = [&](const std::string& path) {
            Stereo stem = load(path);
            if (stem.size() != songLength) {
                throw std::runtime_error(path + " is not as long as the mix");
            }
            return stem;
        };
        std::vector<Stereo> tracks;
        tracks.reserve(members.size() + 1); // One more: the Sub before its compressors.
        for (const Member& member : members) {
            tracks.push_back(loadStem(base + " " + member.name + ".wav"));
        }

        std::vector<std::shared_ptr<engine::Engine>> engines;
        for (std::size_t i = 0; i < members.size(); ++i) {
            auto engine = std::make_shared<engine::Engine>();
            engine->prepare(kRate);
            engine->setTrackInfo({.name = members[i].name,
                                  .colour = members[i].colour,
                                  .index = static_cast<int>(i)});
            engine::InstanceRegistry::shared().add(engine);
            engines.push_back(engine);
        }
        // A second instance on the Sub track, before its two compressors (a sidechain keyed by
        // the kick, then a 4:1 compressor), playing the sub exported with both off. It plays from
        // the start, so it holds the song when its window opens, and joins the other instances
        // only then.
        constexpr std::size_t kSubIndex = 5;
        tracks.push_back(loadStem(base + " Sub Dry.wav"));
        const auto before = std::make_shared<engine::Engine>();
        before->prepare(kRate);
        before->setTrackInfo({.name = members[kSubIndex].name,
                              .colour = members[kSubIndex].colour,
                              .index = static_cast<int>(kSubIndex)});
        engines.push_back(before);
        bool beforeJoined = false;
        engine::Engine& own = *engines.front();
        // The first track's Multi shows the tracks marked shown, as ticked in its Views popover.
        std::vector<bool> ticked;
        ticked.reserve(members.size());
        for (const Member& member : members) {
            ticked.push_back(member.shown);
        }
        const auto showTracks = [&] {
            std::vector<std::uint64_t> ids;
            for (const auto& member : engine::InstanceRegistry::shared().members()) {
                for (std::size_t i = 1; i < ticked.size(); ++i) {
                    if (member.engine == engines[i] && ticked[i]) {
                        ids.push_back(member.serial);
                    }
                }
            }
            own.setShown(std::move(ids));
        };
        showTracks();
        using protocol::SettingId;
        set(own, SettingId::kDisplayMode, film.startMode);
        set(own, SettingId::kTimeBase, "beats");
        set(own, SettingId::kBeatSpan, "oneBar");
        set(own, SettingId::kViewLayout, "stacked");
        set(own, SettingId::kTraceShape, "filled");
        if (const auto mid =
                engine::settingFromJson(SettingId::kChannelViews, nlohmann::json::array({"mid"}))) {
            own.settings().set(SettingId::kChannelViews, *mid);
        }

        // The window goes on the sharpest screen, so the page is filmed at its backing scale.
        NSScreen* screen = NSScreen.mainScreen;
        for (NSScreen* candidate in NSScreen.screens) {
            if (candidate.backingScaleFactor > screen.backingScaleFactor) {
                screen = candidate;
            }
        }
        const NSRect visible = screen.visibleFrame;
        NSWindow* window = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(visible.origin.x + 20,
                                           visible.origin.y + visible.size.height - kEditorHeight -
                                               40,
                                           kEditorWidth, kEditorHeight)
                      styleMask:NSWindowStyleMaskTitled
                        backing:NSBackingStoreBuffered
                          defer:NO
                         screen:screen];
        window.releasedWhenClosed = NO;
        window.title = @"Sineless showcase (filming)";
        NSView* content =
            [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kEditorWidth, kEditorHeight)];
        window.contentView = content;
        window.level = NSFloatingWindowLevel;
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];

        // The window filmed: the kick's, until the film turns to another instance's.
        std::unique_ptr<editor::BareView> editor;
        WKWebView* webView = nil;
        std::shared_ptr<engine::Engine> filmed; // The engine whose window is filmed.
        const auto openWindow = [&](const std::shared_ptr<engine::Engine>& target) {
            if (editor) {
                @autoreleasepool {
                    editor->close();
                }
            }
            editor = std::make_unique<editor::BareView>(target);
            filmed = target;
            editor->resize(static_cast<int>(kEditorWidth), static_cast<int>(kEditorHeight));
            @autoreleasepool {
                editor->open((__bridge void*)content);
            }
            webView = (__bridge WKWebView*)editor->core.webView()->nativeView();
            waitUntil(
                [&] { return evaluate(webView, "String(typeof window.orizonDebug)") == "object"; },
                10.0);
            evaluate(webView, kPageHelpers);
        };
        openWindow(engines.front());

        // The film's state, moved by the script.
        int missing = 0; // Controls the script looked for and did not find.
        double now = 0.0;
        Track<double> zoom(1.0);
        Track<Point> focus(Point{.x = kEditorWidth / 2, .y = kEditorHeight / 2});
        Track<Point> cursor(Point{.x = kEditorWidth * 0.5, .y = kEditorHeight * 0.55});
        double cursorShown = -1.0; // When the cursor appears; it fades in.
        double pressAt = -10.0;
        bool live = true;      // Frames still arrive (not frozen).
        bool hovering = false; // The pointer is over the traces, so the page hears it move.
        bool dragging = false; // A cursor line is held.
        double zoomUntil = -1.0;
        double zoomRate = 0.0; // Wheel delta per frame while zooming.

        const auto quote = [](const std::string& text) { return "'" + text + "'"; };
        const auto json = [&](const std::string& call) {
            const std::string found = evaluate(webView, "window.showcase." + call);
            const auto value = nlohmann::json::parse(found.empty() ? "[]" : found, nullptr, false);
            return value.is_array() ? value : nlohmann::json::array();
        };
        const auto centre = [&](const std::string& selector, const std::string& text = "") {
            const auto value =
                json("centre(" + quote(selector) + (text.empty() ? "" : "," + quote(text)) + ")");
            if (value.size() < 2) {
                std::fprintf(stderr, "not found: %s %s\n", selector.c_str(), text.c_str());
                ++missing;
                return Point{.x = kEditorWidth / 2, .y = kEditorHeight / 2};
            }
            return Point{.x = value[0].get<double>(), .y = value[1].get<double>()};
        };
        const auto box = [&](const std::string& selector) {
            const auto value = json("box(" + quote(selector) + ")");
            return value.size() < 4 ? CGRectMake(0, 0, kEditorWidth, kEditorHeight)
                                    : CGRectMake(value[0].get<double>(), value[1].get<double>(),
                                                 value[2].get<double>(), value[3].get<double>());
        };
        const auto pageCall = [&](const std::string& call) {
            if (evaluate(webView, "window.showcase." + call) == "not found") {
                std::fprintf(stderr, "not found: %s\n", call.c_str());
                ++missing;
            }
        };
        const auto at = [](Point p) { return std::to_string(p.x) + "," + std::to_string(p.y); };
        const auto moveTo = [&](Point target, double duration) {
            cursor.move(now, target, duration);
        };
        const auto click = [&](const std::string& selector, const std::string& text = "") {
            pressAt = now;
            pageCall("click(" + quote(selector) + (text.empty() ? "" : "," + quote(text)) + ")");
        };
        const auto look = [&](double magnify, Point point, double duration) {
            zoom.move(now, magnify, duration);
            focus.move(now, point, duration);
        };
        const Point middle{.x = kEditorWidth / 2, .y = kEditorHeight / 2};
        const auto show = [&](const char* name, bool value) {
            for (std::size_t i = 0; i < members.size(); ++i) {
                if (std::string(members[i].name) == name) {
                    ticked[i] = value;
                }
            }
            showTracks();
        };
        const auto grab = [&](const std::string& selector) {
            pageCall("grab(" + quote(selector) + "," + at(cursor.at(now)) + ")");
            dragging = true;
        };
        const auto release = [&] {
            pageCall("release(" + at(cursor.at(now)) + ")");
            dragging = false;
        };

        // The script: when, and what.
        struct Cue
        {
            double at;
            std::function<void()> run;
        };
        CGRect trace{};
        Point kickHit{};
        const auto typeSpan = [&](const char* bars) {
            pressAt = now;
            pageCall(std::string("type('#beat-span-field','") + bars + "')");
        };
        const auto shape = [&](const char* name) {
            pageCall("click('#layout-details')");
            pageCall(std::string("click('#trace-shape-choice button','") + name + "')");
            pageCall("click('#layout-details')");
        };
        // Where the time cursors land, in page pixels: two upward zero crossings of the kick one
        // cycle apart, as filmed in the zoom the cursors shot uses (measured from a render). The
        // cursors snap to the crossings themselves.
        constexpr double kCycleStartX = 470.7;
        constexpr double kCycleEndX = 718.0;
        // Where the sub's first note starts in the bar, which its compressor takes down most, and
        // how long to zoom into it to show a few of its cycles.
        constexpr double kNoteStart = 0.13;
        // A closed hat's hit in the bar, just after its onset at 3/8, for the zoom to samples.
        constexpr double kHatHit = 0.3765;
        constexpr double kNoteZoom = 0.15;
        // The film turns to the window of the sub before its compressors, in Multi with the sub
        // after them, Compare on Diff.
        const auto turnToBefore = [&] {
            engine::InstanceRegistry::shared().add(before);
            beforeJoined = true;
            std::vector<std::uint64_t> after;
            for (const auto& member : engine::InstanceRegistry::shared().members()) {
                if (member.engine == engines[kSubIndex]) {
                    after.push_back(member.serial);
                }
            }
            before->setShown(std::move(after));
            set(*before, SettingId::kDisplayMode, "multi");
            set(*before, SettingId::kTimeBase, "beats");
            set(*before, SettingId::kBeatSpan, "oneBar");
            set(*before, SettingId::kViewLayout, "stacked");
            set(*before, SettingId::kTraceShape, "filled");
            set(*before, SettingId::kCompare, "on");
            set(*before, SettingId::kCompareLane, "difference");
            openWindow(before);
        };
        // The trailer, building up: it's an oscilloscope; every track; in time with the song;
        // readouts under the pointer; down to the sample; cursors and the Meter; where tracks
        // cancel; what an effect changed. The bass plays while the film is at 4.8-20.8 s, under
        // Multi and the span.
        std::vector<Cue> trailerCues = {
            // One wave: the kick, alone, as the page arrives under the name.
            {.at = 0.0, .run = [&] { look(1.04, middle, 5.0); }},
            // Every track: Mode -> Multi, overlaid for a moment.
            {.at = 5.0, .run = [&] { look(1.0, middle, 0.6); }},
            {.at = 5.2, .run = [&] { cursorShown = now; }},
            {.at = 5.3, .run = [&] { moveTo(centre("#mode-details"), 0.6); }},
            {.at = 6.0, .run = [&] { click("#mode-details"); }},
            {.at = 6.1, .run = [&] { moveTo(centre("#display-mode button", "multi"), 0.4); }},
            {.at = 6.6, .run = [&] { click("#display-mode button", "multi"); }},
            {.at = 7.0, .run = [&] { click("#mode-details"); }},
            {.at = 9.0, .run = [&] { moveTo(centre("#layout-details"), 0.6); }},
            {.at = 9.7, .run = [&] { click("#layout-details"); }},
            {.at = 9.8, .run = [&] { moveTo(centre("#layout button", "overlay"), 0.4); }},
            {.at = 10.3, .run = [&] { click("#layout button", "overlay"); }},
            {.at = 10.7, .run = [&] { click("#layout-details"); }},
            {.at = 12.6,
             .run =
                 [&] {
                     pageCall("click('#layout-details')");
                     pageCall("click('#layout button','stack')");
                     pageCall("click('#layout-details')");
                 }},
            // In time with the song: the span widens from one bar to two, then four.
            {.at = 13.2, .run = [&] { moveTo(centre("#beat-span-field"), 0.7); }},
            {.at = 14.9, .run = [&] { typeSpan("2"); }},
            {.at = 17.0, .run = [&] { typeSpan("4"); }},
            {.at = 20.0, .run = [&] { typeSpan("1"); }},
            // Readouts under the pointer: Hover on, then along the kick.
            {.at = 20.6, .run = [&] { moveTo(centre("#hover-toggle"), 0.8); }},
            {.at = 21.5, .run = [&] { click("#hover-toggle"); }},
            {.at = 21.8,
             .run =
                 [&] {
                     trace = box("#trace");
                     const auto lane = centre("#lane-labels span", "kick");
                     moveTo({.x = trace.origin.x + trace.size.width * 0.12, .y = lane.y + 34}, 0.7);
                 }},
            {.at = 22.6,
             .run =
                 [&] {
                     hovering = true;
                     moveTo({.x = trace.origin.x + trace.size.width * 0.8, .y = cursor.target().y},
                            4.6);
                 }},
            {.at = 27.4,
             .run =
                 [&] {
                     hovering = false;
                     pageCall("leave()");
                     pageCall("click('#hover-toggle')");
                 }},
            // Down to the sample: freeze at a bar's end, zoom into the kick's attack in lines
            // (zoomed to samples, a kick's filled area is a solid block).
            {.at = 27.7, .run = [&] { moveTo(centre("#freeze"), 0.8); }},
            {.at = 28.72,
             .run =
                 [&] {
                     click("#freeze");
                     live = false;
                 }},
            // Into a closed hat, the most detailed sound in the bar, until its samples show.
            {.at = 29.1,
             .run =
                 [&] {
                     trace = box("#trace");
                     const auto lane = centre("#lane-labels span", "closed hat");
                     const Point hat{.x = trace.origin.x + trace.size.width * kHatHit,
                                     .y = lane.y + 30};
                     moveTo(hat, 1.0);
                     look(1.4, {.x = hat.x, .y = hat.y - 40}, 1.4);
                     shape("line");
                 }},
            {.at = 30.4,
             .run =
                 [&] {
                     zoomUntil = 30.85;
                     zoomRate = -1.1;
                 }},
            // Then the kick: back out, and into its start until a few cycles show, for the
            // cursors (the zoom their places were measured in).
            {.at = 32.9,
             .run =
                 [&] {
                     pageCall("reset()");
                     const auto lane = centre("#lane-labels span", "kick");
                     kickHit = {.x = trace.origin.x + 3, .y = lane.y + 30};
                     moveTo(kickHit, 0.4);
                     look(1.0, middle, 0.6);
                 }},
            {.at = 33.4,
             .run =
                 [&] {
                     zoomUntil = 33.6;
                     zoomRate = -1.1;
                 }},
            // Time cursors across one cycle: its length, frequency and note.
            {.at = 33.7, .run = [&] { look(1.0, middle, 0.6); }},
            {.at = 33.8, .run = [&] { moveTo(centre("#time-cursors"), 0.8); }},
            {.at = 34.7, .run = [&] { click("#time-cursors"); }},
            {.at = 35.0,
             .run =
                 [&] {
                     moveTo({.x = centre("#cursor-a").x,
                             .y = trace.origin.y + trace.size.height * 0.42},
                            0.7);
                 }},
            {.at = 35.8,
             .run =
                 [&] {
                     grab("#cursor-a");
                     moveTo({.x = kCycleStartX, .y = cursor.target().y}, 0.9);
                 }},
            {.at = 36.8, .run = [&] { release(); }},
            {.at = 37.0,
             .run =
                 [&] {
                     moveTo({.x = centre("#cursor-b").x,
                             .y = trace.origin.y + trace.size.height * 0.42},
                            0.7);
                 }},
            {.at = 37.8,
             .run =
                 [&] {
                     grab("#cursor-b");
                     moveTo({.x = kCycleEndX, .y = cursor.target().y}, 0.9);
                 }},
            {.at = 38.8, .run = [&] { release(); }},
            // The readout, close up. Then the whole bar again, and the Meter on it: loudness
            // needs more than the few cycles zoomed into.
            {.at = 39.1, .run = [&] { look(1.9, centre("#cursor-readout"), 1.0); }},
            {.at = 41.8,
             .run =
                 [&] {
                     pageCall("click('#time-cursors')");
                     pageCall("reset()");
                     shape("filled");
                     pageCall("click('#meter-toggle')");
                 }},
            {.at = 42.0, .run = [&] { look(1.6, centre("#cursor-readout"), 0.8); }},
            {.at = 45.8,
             .run =
                 [&] {
                     pageCall("click('#meter-toggle')");
                     pageCall("click('#freeze')");
                     live = true;
                     look(1.0, middle, 0.8);
                 }},
            // Where tracks cancel: the kick and its sub layer alone, overlaid, Compare on Sum.
            // In this song they cancel by up to 21 dB where both sound.
            {.at = 46.2,
             .run =
                 [&] {
                     for (const char* name : {"Bass", "Snare", "Closed Hat", "Pluck"}) {
                         show(name, false);
                     }
                     show("Sub", true);
                 }},
            {.at = 46.3, .run = [&] { moveTo(centre("#views-details"), 0.5); }},
            {.at = 46.9, .run = [&] { click("#views-details"); }},
            {.at = 47.0, .run = [&] { moveTo(centre("#compare button", "sum"), 0.4); }},
            {.at = 47.5, .run = [&] { click("#compare button", "sum"); }},
            {.at = 47.9, .run = [&] { click("#views-details"); }},
            {.at = 48.4, .run = [&] { moveTo(centre("#layout-details"), 0.5); }},
            {.at = 49.0, .run = [&] { click("#layout-details"); }},
            {.at = 49.1, .run = [&] { moveTo(centre("#layout button", "overlay"), 0.4); }},
            {.at = 49.6, .run = [&] { click("#layout button", "overlay"); }},
            {.at = 50.0, .run = [&] { click("#layout-details"); }},
            {.at = 50.4,
             .run =
                 [&] {
                     moveTo({.x = kEditorWidth * 0.85, .y = kEditorHeight * 0.9}, 1.0);
                     look(1.0, middle, 1.0);
                 }},
            // What an effect changed: the window of the sub before its compressors, in Multi
            // with the sub after them, Compare on Diff.
            {.at = 58.2,
             .run =
                 [&] {
                     turnToBefore();
                     look(1.0, middle, 0.1);
                 }},
            // Then freeze, and zoom into a note's start, where the compressor bites hardest:
            // its peaks come down by about 2.5 dB, a quarter of their height.
            {.at = 63.4,
             .run =
                 [&] {
                     pageCall("click('#freeze')");
                     live = false;
                     trace = box("#trace");
                     const auto lane = centre("#lane-labels span", "difference");
                     moveTo({.x = trace.origin.x + trace.size.width * kNoteStart, .y = lane.y + 40},
                            0.1);
                 }},
            {.at = 63.6,
             .run =
                 [&] {
                     zoomUntil = 63.6 + kNoteZoom;
                     zoomRate = -1.1;
                 }},
            {.at = 64.2,
             .run =
                 [&] {
                     const auto lane = centre("#lane-labels span", "difference");
                     look(1.15, {.x = 0, .y = lane.y + 40}, 1.2);
                 }},
            {.at = 70.2, .run = [&] { look(1.0, middle, 0.8); }},
        };
        // The vertical cut: every track; down to the sample; where tracks cancel; what an effect
        // changed. Its shots change in cuts: the page's controls are clicked without a pointer, and
        // the camera, at most 1.5 to 2 times, moves in on the shot's lane with its label at the
        // left edge (at 1.5 the page's whole height still shows, so only 2 moves it up or down).
        const auto onLane = [&](const char* label, double magnify, double duration) {
            const auto lane = centre("#lane-labels span", label);
            look(magnify, {.x = 0, .y = lane.y + 30}, duration);
        };
        std::vector<Cue> verticalCues = {
            {.at = 0.0, .run = [&] { look(1.05, middle, 4.0); }},
            // Into a closed hat, the most detailed sound in the bar: freeze at a bar's end, lines,
            // and the wheel into its hit until its samples show.
            {.at = 4.0,
             .run =
                 [&] {
                     trace = box("#trace");
                     const auto lane = centre("#lane-labels span", "closed hat");
                     const Point hat{.x = trace.origin.x + trace.size.width * kHatHit,
                                     .y = lane.y + 30};
                     moveTo(hat, 0.1);
                     look(2.0, {.x = hat.x, .y = hat.y - 40}, 1.2);
                 }},
            {.at = 5.92,
             .run =
                 [&] {
                     pageCall("click('#freeze')");
                     live = false;
                 }},
            {.at = 6.0, .run = [&] { shape("line"); }},
            {.at = 6.4,
             .run =
                 [&] {
                     zoomUntil = 6.85;
                     zoomRate = -1.1;
                 }},
            // Where tracks cancel: the whole bar again, live; the kick and its sub layer alone,
            // overlaid, Compare on Sum, the camera on the sum's lane.
            {.at = 10.0,
             .run =
                 [&] {
                     pageCall("reset()");
                     shape("filled");
                     pageCall("click('#freeze')");
                     live = true;
                     for (const char* name : {"Bass", "Snare", "Closed Hat", "Pluck"}) {
                         show(name, false);
                     }
                     show("Sub", true);
                     pageCall("click('#views-details')");
                     pageCall("click('#compare button','sum')");
                     pageCall("click('#views-details')");
                     pageCall("click('#layout-details')");
                     pageCall("click('#layout button','overlay')");
                     pageCall("click('#layout-details')");
                     look(1.0, middle, 0.0); // A cut: the camera too.
                 }},
            {.at = 10.2, .run = [&] { onLane("sum", 1.5, 0.8); }},
            // What an effect changed: the sub before its compressors against the sub after them;
            // then freeze, and the wheel into a note's start, where the compressor bites hardest.
            {.at = 16.6,
             .run =
                 [&] {
                     turnToBefore();
                     look(1.0, middle, 0.0);
                 }},
            {.at = 17.0, .run = [&] { onLane("difference", 1.5, 0.8); }},
            {.at = 18.6,
             .run =
                 [&] {
                     pageCall("click('#freeze')");
                     live = false;
                     trace = box("#trace");
                     const auto lane = centre("#lane-labels span", "difference");
                     moveTo({.x = trace.origin.x + trace.size.width * kNoteStart, .y = lane.y + 40},
                            0.1);
                 }},
            {.at = 18.8,
             .run =
                 [&] {
                     zoomUntil = 18.8 + kNoteZoom;
                     zoomRate = -1.1;
                 }},
            {.at = 22.4, .run = [&] { look(1.0, middle, 0.6); }},
        };
        const std::vector<Cue>& cues = film.name == "vertical" ? verticalCues : trailerCues;
        std::size_t nextCue = 0;

        struct Caption
        {
            double from;
            double to;
            Place place;
            const char* headline;
            const char* detail;
        };
        const std::vector<Caption> trailerCaptions{{
            {.from = 7.0,
             .to = 13.0,
             .place = Place::kBottom,
             .headline = "Every track. All at once.",
             .detail = "Each track with Sineless gets a lane in its colour, lined up in time."},
            {.from = 13.6,
             .to = 20.6,
             .place = Place::kBottom,
             .headline = "In time with your song.",
             .detail = "The sweep follows your host's bars, from an eighth of a bar to 16."},
            {.from = 22.0,
             .to = 27.6,
             .place = Place::kBottom,
             .headline = "Point anywhere to read it.",
             .detail = "Hover shows the time and level under the pointer."},
            {.from = 29.4,
             .to = 33.4,
             .place = Place::kBottom,
             .headline = "Freeze, then zoom to the sample.",
             .detail = "Every sample, joined by the wave it makes."},
            {.from = 35.2,
             .to = 41.6,
             .place = Place::kBottom,
             .headline = "Measure time, frequency and pitch.",
             .detail = "Time cursors snap to zero crossings and peaks."},
            {.from = 42.2,
             .to = 45.8,
             .place = Place::kBottom,
             .headline = "And meter what's on screen.",
             .detail = "Peak, true peak, RMS, crest, loudness and correlation."},
            {.from = 50.6,
             .to = 57.4,
             .place = Place::kTop,
             .headline = "See where tracks cancel.",
             .detail = "Compare shades where their sum falls, and says how deep."},
            {.from = 59.4,
             .to = 63.6,
             .place = Place::kTop,
             .headline = "See what every plugin does.",
             .detail = "One Sineless before an effect, one after, and the difference."},
            {.from = 64.4,
             .to = 70.2,
             .place = Place::kTop,
             .headline = "Here, a compressor on the sub.",
             .detail = "Red is what it took away: the top of every peak."},
            {.from = 70.6,
             .to = 73.8,
             .place = Place::kBottom,
             .headline = "Free. Open source. Zero latency.",
             .detail = ""},
            {.from = 73.8,
             .to = 77.0,
             .place = Place::kBottom,
             .headline = "macOS and Windows. VST3 and AU.",
             .detail = ""},
        }};
        // The vertical's, above the page; where they sit does not matter.
        const std::vector<Caption> verticalCaptions{{
            {.from = -1.0, // In view from the first frame.
             .to = 3.9,
             .place = Place::kTop,
             .headline = "Every track. All at once.",
             .detail = "Each track with Sineless gets a lane in its colour, lined up in time."},
            {.from = 4.2,
             .to = 9.8,
             .place = Place::kTop,
             .headline = "Down to the sample.",
             .detail = "Freeze, then zoom until every sample shows."},
            {.from = 10.3,
             .to = 15.9,
             .place = Place::kTop,
             .headline = "See where tracks cancel.",
             .detail = "Compare shades where their sum falls, and says how deep."},
            {.from = 17.2,
             .to = 22.8,
             .place = Place::kTop,
             .headline = "See what every plugin does.",
             .detail = "A compressor on the sub: red is what it took away."},
        }};
        const std::vector<Caption>& captions =
            film.name == "vertical" ? verticalCaptions : trailerCaptions;

        Encoder encoder(options.out, video);
        CGImageRef background = makeBackground(video);
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        // The song's sample the preroll starts at: a bar before the film's start, wrapped into the
        // loop, so a film that starts at the song's start plays the loop's last bar first.
        const auto loopLength = static_cast<std::int64_t>(songLength);
        const auto songStart = static_cast<std::uint64_t>(
            ((std::llround((film.songStart - kPreroll) * kRate) % loopLength) + loopLength) %
            loopLength);
        // The host's position at the preroll's start: the same start, on the set's clock.
        const double hostStart = kSetStart + film.songStart - kPreroll;
        std::printf("song from sample %llu; host from %.3f s\n",
                    static_cast<unsigned long long>(songStart), hostStart);
        std::uint64_t sample = 0; // Played so far, from the preroll's start.
        // One frame of audio into every engine, on one host clock. The filmed engine records
        // last: in Multi its frame places the other lanes from their own captures, which then
        // already hold the block, not one block less.
        const auto play = [&] {
            std::vector<float> left(kBlock);
            std::vector<float> right(kBlock);
            const double seconds = hostStart + static_cast<double>(sample) / kRate;
            std::vector<std::size_t> order;
            order.reserve(engines.size());
            for (std::size_t track = 0; track < engines.size(); ++track) {
                if (engines[track] != filmed) {
                    order.push_back(track);
                }
            }
            for (std::size_t track = 0; track < engines.size(); ++track) {
                if (engines[track] == filmed) {
                    order.push_back(track);
                }
            }
            for (const std::size_t track : order) {
                for (int i = 0; i < kBlock; ++i) {
                    const auto index =
                        (songStart + sample + static_cast<std::uint64_t>(i)) % songLength;
                    left[static_cast<std::size_t>(i)] = tracks[track].left[index];
                    right[static_cast<std::size_t>(i)] = tracks[track].right[index];
                }
                std::array<const float*, 2> channels{left.data(), right.data()};
                // No arrival stamped: the film's time is stepped, not real.
                engines[track]->recordBlock(
                    channels.data(), 2, 0, kBlock, engine::BlockStamping::none(), kRate, [&] {
                        return engine::HostTimeline{.playing = true,
                                                    .positionValid = true,
                                                    .quarterNotes = seconds * kTempo / 60.0,
                                                    .tempoValid = true,
                                                    .tempo = kTempo,
                                                    .timeSignatureValid = true,
                                                    .numerator = 4,
                                                    .denominator = 4,
                                                    .secondsValid = true,
                                                    .seconds = seconds};
                    });
            }
            sample += static_cast<std::uint64_t>(kBlock);
        };
        // A live step waits for the page to hold the frame made from its own block, not any
        // frame: with no arrival stamped, the engine ends the sweep at its newest sample, so that
        // frame shows the playhead at the block's end. Compared modulo the span, because a block
        // ending on a cycle's boundary is shown as the next cycle with its cursor at the end.
        // Within a quarter of a block: the frame before is a whole block behind.
        constexpr double kPlayheadTolerance =
            kBlock / 4.0 / kRate * kTempo / 60.0; // Quarter notes.
        int stale = 0; // Steps whose own frame never came; their video frame may repeat.
        const auto step = [&](double pageTime) {
            evaluate(webView,
                     "window.showcase.now = " + std::to_string(pageTime * 1000.0) + "; ''");
            play();
            if (!live) {
                return;
            }
            const double wanted = (hostStart + static_cast<double>(sample) / kRate) * kTempo / 60.0;
            std::string shown;
            const auto ownFrame = [&] {
                shown = evaluate(webView, "(f => f && f.cursor >= 0 ? (f.cycleStart + f.cursor * "
                                          "f.spanQuarterNotes) + ' ' + f.spanQuarterNotes : '')"
                                          "(window.orizonDebug.lastFrame)");
                const std::size_t gap = shown.find(' ');
                if (gap == std::string::npos) {
                    return false; // No frame yet, or no sweep in time with the song.
                }
                const double position = std::stod(shown.substr(0, gap));
                const double span = std::stod(shown.substr(gap + 1));
                if (!(span > 0.0)) {
                    return false;
                }
                const double off =
                    position - wanted - span * std::floor((position - wanted) / span);
                return std::min(off, span - off) < kPlayheadTolerance;
            };
            bool met = false;
            waitUntil(
                [&] {
                    met = ownFrame();
                    return met;
                },
                2.0);
            if (!met) {
                ++stale;
                const auto block = static_cast<long long>(sample / kBlock) - 1;
                const long long video = block - static_cast<long long>(kPreroll * kFps);
                std::fprintf(stderr,
                             "showcase: %s %lld: no frame of its own in 2 s; playhead wanted at "
                             "%.4f quarter notes, the page shows \"%s\" (position, span)\n",
                             video >= 0 ? "video frame" : "preroll step",
                             video >= 0 ? video : block, wanted, shown.c_str());
            }
        };

        // Preroll: a bar plays before filming starts, so the sweep is full.
        const int prerollFrames = static_cast<int>(kPreroll * kFps);
        for (int f = 0; f < prerollFrames; ++f) {
            step(static_cast<double>(f) / kFps);
        }

        const int total =
            options.frames > 0 ? options.frames : static_cast<int>(film.seconds * kFps);
        // The soundtrack for video frame `index`: the song's mix, faded in and out.
        int soundFrames = 0;
        const auto appendSound = [&](int index) {
            std::vector<float> mix(std::size_t{2} * kBlock);
            for (int i = 0; i < kBlock; ++i) {
                const double t = static_cast<double>(index) / kFps + static_cast<double>(i) / kRate;
                const double fade =
                    std::min(clamp01(t / film.fadeIn), clamp01((film.seconds - t) / 2.5));
                const auto position =
                    (songStart + static_cast<std::uint64_t>(std::llround((kPreroll + t) * kRate))) %
                    songLength;
                mix[2 * static_cast<std::size_t>(i)] =
                    static_cast<float>(fade * mixdown.left[position]);
                mix[2 * static_cast<std::size_t>(i) + 1] =
                    static_cast<float>(fade * mixdown.right[position]);
            }
            encoder.appendAudio(mix, static_cast<std::int64_t>(index) * kBlock);
        };

        const auto started = std::chrono::steady_clock::now();
        for (int f = 0; f < total; ++f) {
            now = static_cast<double>(f) / kFps;
            step(kPreroll + now);
            while (nextCue < cues.size() && cues[nextCue].at <= now + 1e-9) {
                cues[nextCue++].run();
            }
            const Point pointer = cursor.at(now);
            if (now < zoomUntil) {
                pageCall("zoom(" + at(pointer) + "," + std::to_string(zoomRate) + ")");
            }
            if (hovering) {
                pageCall("hover(" + at(pointer) + ")");
            }
            if (dragging) {
                pageCall("drag(" + at(pointer) + ")");
            }
            settle(webView);
            CGImageRef page = snapshot(webView);
            if (f == 0 && page != nullptr) {
                std::printf("page filmed at %zux%zu\n", CGImageGetWidth(page),
                            CGImageGetHeight(page));
            }

            CVPixelBufferRef buffer = encoder.frame();
            CVPixelBufferLockBaseAddress(buffer, 0);
            CGContextRef context =
                CGBitmapContextCreate(CVPixelBufferGetBaseAddress(buffer), video.width,
                                      video.height, 8, CVPixelBufferGetBytesPerRow(buffer), space,
                                      static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst) |
                                          kCGBitmapByteOrder32Little);
            CGContextTranslateCTM(context, 0, video.height);
            CGContextScaleCTM(context, 1, -1);
            const CGRect whole = CGRectMake(0, 0, video.width, video.height);
            drawImage(context, background, whole);

            // Intro: the page arrives as the drop lands, and the name shows over it, dimmed, for a
            // few seconds. A dip to dark as the film turns to another window. Outro: the page
            // gives way to the name, the tagline and the address.
            const double wordmark = film.wordmarkTo > film.wordmarkFrom
                                        ? shown(now, film.wordmarkFrom, film.wordmarkTo, 0.6, 0.6)
                                        : 0.0;
            const double dip =
                film.dipTo > film.dipFrom ? shown(now, film.dipFrom, film.dipTo, 0.5, 0.5) : 0.0;
            const double arrive = easeOut((now - film.pageArrives) / 2.0);
            const double leave = smooth((now - film.pageLeaves) / 0.8);
            const double opacity = smooth((now - film.pageArrives) / 1.2) * (1 - leave) *
                                   (1 - 0.65 * wordmark) * (1 - dip);
            const double settleScale = 1.03 - 0.03 * arrive + 0.03 * leave;
            const Camera view = framed({.zoom = zoom.at(now), .focus = focus.at(now)}, video);
            drawPage(context, video, page, view, settleScale, opacity);
            drawLockup(context, video, wordmark, film.wordmarkY, "An oscilloscope for your mix");
            if (!film.popovers) {
                // The brand stands above the page while it shows.
                drawLockup(context, video, 1 - leave, 345, "", "", 36);
            }
            for (const Caption& caption : captions) {
                const double visible = shown(now, caption.from, caption.to, 0.45, 0.45);
                if (film.popovers) {
                    drawCaption(context, video, caption.headline, caption.detail, caption.place,
                                visible);
                } else {
                    drawHeadline(context, video, caption.headline, caption.detail, 440, visible);
                }
            }
            if (film.pointer) {
                const double cursorAlpha = cursorShown < 0.0
                                               ? 0.0
                                               : smooth((now - cursorShown) / 0.4) *
                                                     (1 - smooth((now - film.pointerHides) / 0.4));
                const double press = now - pressAt < 0.4 ? (now - pressAt) / 0.4 : 0.0;
                drawCursor(context, toVideo(view, video, settleScale, pointer), cursorAlpha, press,
                           dragging);
            }
            drawLockup(context, video, smooth((now - film.endCard) / 0.8), film.endCardY,
                       "See every wave you mix.", "orizonaudio.com");
            const double black = smooth((now - (film.seconds - 0.7)) / 0.7);
            if (black > 0.0) {
                CGColorRef shade = rgba(0, 0, 0, black);
                CGContextSetFillColorWithColor(context, shade);
                CGContextFillRect(context, whole);
                CGColorRelease(shade);
            }
            CGContextRelease(context);
            CVPixelBufferUnlockBaseAddress(buffer, 0);
            if (page != nullptr) {
                CGImageRelease(page);
            }
            while (soundFrames <= f) {
                appendSound(soundFrames++);
            }
            encoder.append(buffer, f, [&] {
                if (soundFrames >= total) {
                    return false;
                }
                appendSound(soundFrames++);
                return true;
            });

            if (f % kFps == 0) {
                const double elapsed =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started)
                        .count();
                std::printf("%5.1f s of %.0f filmed (%.0f s so far)\n", now, film.seconds, elapsed);
                std::fflush(stdout);
            }
        }
        encoder.finish();
        CGImageRelease(background);
        CGColorSpaceRelease(space);
        @autoreleasepool {
            editor->close();
        }
        for (const auto& engine : engines) {
            if (engine != before || beforeJoined) {
                engine::InstanceRegistry::shared().remove(*engine);
            }
        }
        std::printf("wrote %s\n", options.out.c_str());
        if (missing > 0) {
            std::fprintf(stderr, "showcase: %d controls not found; shots are missing\n", missing);
        }
        if (stale > 0) {
            std::fprintf(stderr,
                         "showcase: %d steps filmed without their own frame; they may repeat\n",
                         stale);
        }
        if (missing > 0 || stale > 0) {
            return 1;
        }
    }
    return 0;
}

} // namespace

int main(int argc, const char* argv[])
{
    try {
        return run(parse(std::span(argv, static_cast<std::size_t>(argc))));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "showcase: %s\n", error.what());
        return 1;
    }
}
