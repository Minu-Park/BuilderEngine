#include "CodePalette.h"

#include <algorithm>
#include <cmath>

namespace {

double linearChannel(int value) {
    const double c = value / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor& color) {
    return 0.2126 * linearChannel(color.red()) + 0.7152 * linearChannel(color.green())
        + 0.0722 * linearChannel(color.blue());
}

QColor blend(const QColor& from, const QColor& to, double t) {
    const double u = std::clamp(t, 0.0, 1.0);
    auto channel = [&](int a, int b) { return static_cast<int>(std::lround(a * (1.0 - u) + b * u)); };
    return QColor(channel(from.red(), to.red()), channel(from.green(), to.green()), channel(from.blue(), to.blue()));
}

// Raises an anchor's HSL lightness so it stays readable on a dark surface.
QColor lightenForDark(const QColor& anchor) {
    int h = 0;
    int s = 0;
    int l = 0;
    anchor.getHsl(&h, &s, &l);
    if (h < 0) {
        return anchor;
    }
    const int lightness = std::clamp(std::max(l, 173), 0, 209); // >= ~0.68, <= ~0.82
    return QColor::fromHsl(h, s, lightness);
}

QColor anchor(const char* hex, bool dark) {
    const QColor color = QColor::fromString(QString::fromLatin1(hex));
    return dark ? lightenForDark(color) : color;
}

} // namespace

CodePalette::CodePalette(QObject* parent)
    : QObject(parent)
    , text_(QStringLiteral("#111827"))
    , secondaryText_(QStringLiteral("#475569"))
    , disabledText_(QStringLiteral("#94a3b8"))
    , surface_(QStringLiteral("#ffffff"))
    , workspace_(QStringLiteral("#f8fafc"))
    , border_(QStringLiteral("#e2e8f0"))
    , selection_(QStringLiteral("#dbeafe"))
    , selectionAccent_(QStringLiteral("#2563eb"))
    , error_(QStringLiteral("#dc2626"))
    , errorText_(QStringLiteral("#b91c1c"))
    , warning_(QStringLiteral("#d97706"))
    , warningText_(QStringLiteral("#92400e"))
    , success_(QStringLiteral("#059669"))
    , hover_(QStringLiteral("#f1f5f9"))
    , itemHover_(QStringLiteral("#e2e8f0")) {
    recompute();
}

void CodePalette::setInput(QColor& target, const QColor& color) {
    if (!color.isValid() || target == color) {
        return;
    }
    target = color;
    recompute();
    emit paletteChanged();
}

void CodePalette::setText(const QColor& color) { setInput(text_, color); }
void CodePalette::setSecondaryText(const QColor& color) { setInput(secondaryText_, color); }
void CodePalette::setDisabledText(const QColor& color) { setInput(disabledText_, color); }
void CodePalette::setSurface(const QColor& color) { setInput(surface_, color); }
void CodePalette::setWorkspace(const QColor& color) { setInput(workspace_, color); }
void CodePalette::setBorder(const QColor& color) { setInput(border_, color); }
void CodePalette::setSelection(const QColor& color) { setInput(selection_, color); }
void CodePalette::setSelectionAccent(const QColor& color) { setInput(selectionAccent_, color); }
void CodePalette::setError(const QColor& color) { setInput(error_, color); }
void CodePalette::setErrorText(const QColor& color) { setInput(errorText_, color); }
void CodePalette::setWarning(const QColor& color) { setInput(warning_, color); }
void CodePalette::setWarningText(const QColor& color) { setInput(warningText_, color); }
void CodePalette::setSuccess(const QColor& color) { setInput(success_, color); }
void CodePalette::setHover(const QColor& color) { setInput(hover_, color); }
void CodePalette::setItemHover(const QColor& color) { setInput(itemHover_, color); }

void CodePalette::recompute() {
    dark_ = relativeLuminance(surface_) < 0.5;

    // Hue roles: legacy anchors on light surfaces, lightened on dark ones.
    keyword_ = anchor("#1e3a8a", dark_);              // CppHighlighter keyword
    string_ = anchor("#b56917", dark_);               // CppHighlighter string
    number_ = anchor("#b45309", dark_);               // CppHighlighter number
    preprocessor_ = anchor("#097969", dark_);         // CppHighlighter preprocessor
    functionCall_ = anchor("#2b5b84", dark_);         // CppHighlighter function
    namespaceType_ = anchor("#115e59", dark_);        // CppHighlighter namespace/type
    semanticClass_ = anchor("#115e59", dark_);        // semantic class/type/...
    semanticFunction_ = anchor("#2b5b84", dark_);     // semantic function/method
    semanticEnumConstant_ = anchor("#9f1239", dark_); // semantic enumConstant/macro
    emphasizedCall_ = anchor("#e5007d", dark_);       // dialect emphasized calls
    // Completion-kind anchors (legacy CompletionItemDelegate colors).
    completionFunction_ = anchor("#2b5b84", dark_);   // function/method/constructor
    completionClass_ = anchor("#115e59", dark_);      // class/struct
    completionVariable_ = anchor("#334155", dark_);   // variable/field/property
    completionConstant_ = anchor("#9f1239", dark_);   // constant/enum
    completionKeyword_ = anchor("#1e3a8a", dark_);    // keyword

    // Neutral roles map directly from base roles.
    comment_ = secondaryText_;
    gutterCurrent_ = selectionAccent_.isValid() ? selectionAccent_ : keyword_;
    const QColor hoverRole = hover_.isValid() ? hover_ : itemHover_;
    currentLine_ = blend(surface_, hoverRole, 0.55);
    occurrence_ = selection_;
    occurrence_.setAlphaF(0.35);
    errorLine_ = blend(surface_, error_, 0.16);
}

QColor CodePalette::markerAccent(int index) const {
    if (index == 0) {
        return anchor("#2563eb", dark_);
    }
    if (index == 1) {
        return anchor("#7c3aed", dark_);
    }
    // Further markers rotate the init hue so each keeps a distinct accent.
    QColor color = markerAccent(0);
    int h = 0;
    int s = 0;
    int l = 0;
    color.getHsl(&h, &s, &l);
    if (h >= 0) {
        int hue = h + 47 * (index - 1);
        while (hue >= 360) {
            hue -= 360;
        }
        color = QColor::fromHsl(hue, s, l);
    }
    return color;
}

QColor CodePalette::markerLine(int index) const {
    if (!dark_) {
        if (index == 0) {
            return QColor(QStringLiteral("#eff6ff"));
        }
        if (index == 1) {
            return QColor(QStringLiteral("#f5f3ff"));
        }
        return blend(surface_, markerAccent(index), 0.12);
    }
    // On dark surfaces the line background is a dark tint of the (lightened)
    // accent, keeping light text readable.
    return blend(surface_, markerAccent(index), 0.28);
}
