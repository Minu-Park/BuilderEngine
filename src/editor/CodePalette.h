#pragma once

#include <QColor>
#include <QObject>
#include <QtQml/qqmlregistration.h>

// Builder.Editor-local palette derived from Ui.Theme base roles.
//
// Inputs are the PlaygroundUI base roles (text, surface, error, ...); the
// editor binds them from Ui.Theme.colors. Derived roles either map a neutral
// base role directly or use a legacy QCodeEditor hue as the light-theme
// anchor, lightened on dark surfaces so contrast holds. See the mapping
// table in docs/architecture.md. Changing any input recomputes the derived
// roles and emits paletteChanged so presentations recolor live.
class CodePalette : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // Base-role inputs (bound from Ui.Theme.colors by the host view).
    Q_PROPERTY(QColor text READ text WRITE setText NOTIFY paletteChanged)
    Q_PROPERTY(QColor secondaryText READ secondaryText WRITE setSecondaryText NOTIFY paletteChanged)
    Q_PROPERTY(QColor disabledText READ disabledText WRITE setDisabledText NOTIFY paletteChanged)
    Q_PROPERTY(QColor surface READ surface WRITE setSurface NOTIFY paletteChanged)
    Q_PROPERTY(QColor workspace READ workspace WRITE setWorkspace NOTIFY paletteChanged)
    Q_PROPERTY(QColor border READ border WRITE setBorder NOTIFY paletteChanged)
    Q_PROPERTY(QColor selection READ selection WRITE setSelection NOTIFY paletteChanged)
    Q_PROPERTY(QColor selectionAccent READ selectionAccent WRITE setSelectionAccent NOTIFY paletteChanged)
    Q_PROPERTY(QColor error READ error WRITE setError NOTIFY paletteChanged)
    Q_PROPERTY(QColor errorText READ errorText WRITE setErrorText NOTIFY paletteChanged)
    Q_PROPERTY(QColor warning READ warning WRITE setWarning NOTIFY paletteChanged)
    Q_PROPERTY(QColor warningText READ warningText WRITE setWarningText NOTIFY paletteChanged)
    Q_PROPERTY(QColor success READ success WRITE setSuccess NOTIFY paletteChanged)
    Q_PROPERTY(QColor hover READ hover WRITE setHover NOTIFY paletteChanged)
    Q_PROPERTY(QColor itemHover READ itemHover WRITE setItemHover NOTIFY paletteChanged)
    // Derived roles.
    Q_PROPERTY(QColor keyword READ keyword NOTIFY paletteChanged)
    Q_PROPERTY(QColor string READ string NOTIFY paletteChanged)
    Q_PROPERTY(QColor number READ number NOTIFY paletteChanged)
    Q_PROPERTY(QColor preprocessor READ preprocessor NOTIFY paletteChanged)
    Q_PROPERTY(QColor functionCall READ functionCall NOTIFY paletteChanged)
    Q_PROPERTY(QColor namespaceType READ namespaceType NOTIFY paletteChanged)
    Q_PROPERTY(QColor semanticClass READ semanticClass NOTIFY paletteChanged)
    Q_PROPERTY(QColor semanticFunction READ semanticFunction NOTIFY paletteChanged)
    Q_PROPERTY(QColor semanticEnumConstant READ semanticEnumConstant NOTIFY paletteChanged)
    Q_PROPERTY(QColor emphasizedCall READ emphasizedCall NOTIFY paletteChanged)
    Q_PROPERTY(QColor comment READ comment NOTIFY paletteChanged)
    Q_PROPERTY(QColor currentLine READ currentLine NOTIFY paletteChanged)
    Q_PROPERTY(QColor occurrence READ occurrence NOTIFY paletteChanged)
    Q_PROPERTY(QColor errorLine READ errorLine NOTIFY paletteChanged)
    Q_PROPERTY(QColor errorUnderline READ errorUnderline NOTIFY paletteChanged)
    Q_PROPERTY(QColor warningUnderline READ warningUnderline NOTIFY paletteChanged)
    Q_PROPERTY(QColor noteUnderline READ noteUnderline NOTIFY paletteChanged)
    Q_PROPERTY(QColor gutterCurrent READ gutterCurrent NOTIFY paletteChanged)
    Q_PROPERTY(QColor gutterLineNumber READ gutterLineNumber NOTIFY paletteChanged)
    Q_PROPERTY(QColor gutterContinuation READ gutterContinuation NOTIFY paletteChanged)
    Q_PROPERTY(QColor marker0Accent READ marker0Accent NOTIFY paletteChanged)
    Q_PROPERTY(QColor marker1Accent READ marker1Accent NOTIFY paletteChanged)
    Q_PROPERTY(QColor marker0Line READ marker0Line NOTIFY paletteChanged)
    Q_PROPERTY(QColor marker1Line READ marker1Line NOTIFY paletteChanged)
    // Completion-kind roles (legacy CompletionItemDelegate anchors, lightened
    // on dark surfaces like the other hue roles; annotation is muted).
    Q_PROPERTY(QColor completionFunction READ completionFunction NOTIFY paletteChanged)
    Q_PROPERTY(QColor completionClass READ completionClass NOTIFY paletteChanged)
    Q_PROPERTY(QColor completionVariable READ completionVariable NOTIFY paletteChanged)
    Q_PROPERTY(QColor completionConstant READ completionConstant NOTIFY paletteChanged)
    Q_PROPERTY(QColor completionKeyword READ completionKeyword NOTIFY paletteChanged)
    Q_PROPERTY(QColor completionAnnotation READ completionAnnotation NOTIFY paletteChanged)
    Q_PROPERTY(bool dark READ dark NOTIFY paletteChanged)

public:
    explicit CodePalette(QObject* parent = nullptr);

    QColor text() const { return text_; }
    QColor secondaryText() const { return secondaryText_; }
    QColor disabledText() const { return disabledText_; }
    QColor surface() const { return surface_; }
    QColor workspace() const { return workspace_; }
    QColor border() const { return border_; }
    QColor selection() const { return selection_; }
    QColor selectionAccent() const { return selectionAccent_; }
    QColor error() const { return error_; }
    QColor errorText() const { return errorText_; }
    QColor warning() const { return warning_; }
    QColor warningText() const { return warningText_; }
    QColor success() const { return success_; }
    QColor hover() const { return hover_; }
    QColor itemHover() const { return itemHover_; }

    void setText(const QColor& color);
    void setSecondaryText(const QColor& color);
    void setDisabledText(const QColor& color);
    void setSurface(const QColor& color);
    void setWorkspace(const QColor& color);
    void setBorder(const QColor& color);
    void setSelection(const QColor& color);
    void setSelectionAccent(const QColor& color);
    void setError(const QColor& color);
    void setErrorText(const QColor& color);
    void setWarning(const QColor& color);
    void setWarningText(const QColor& color);
    void setSuccess(const QColor& color);
    void setHover(const QColor& color);
    void setItemHover(const QColor& color);

    QColor keyword() const { return keyword_; }
    QColor string() const { return string_; }
    QColor number() const { return number_; }
    QColor preprocessor() const { return preprocessor_; }
    QColor functionCall() const { return functionCall_; }
    QColor namespaceType() const { return namespaceType_; }
    QColor semanticClass() const { return semanticClass_; }
    QColor semanticFunction() const { return semanticFunction_; }
    QColor semanticEnumConstant() const { return semanticEnumConstant_; }
    QColor emphasizedCall() const { return emphasizedCall_; }
    QColor comment() const { return comment_; }
    QColor currentLine() const { return currentLine_; }
    QColor occurrence() const { return occurrence_; }
    QColor errorLine() const { return errorLine_; }
    QColor errorUnderline() const { return error_; }
    QColor warningUnderline() const { return warning_; }
    // Information and hint diagnostics.
    QColor noteUnderline() const { return secondaryText_; }
    QColor gutterCurrent() const { return gutterCurrent_; }
    QColor gutterLineNumber() const { return secondaryText_; }
    QColor gutterContinuation() const { return disabledText_; }
    QColor marker0Accent() const { return markerAccent(0); }
    QColor marker1Accent() const { return markerAccent(1); }
    QColor marker0Line() const { return markerLine(0); }
    QColor marker1Line() const { return markerLine(1); }
    QColor completionFunction() const { return completionFunction_; }
    QColor completionClass() const { return completionClass_; }
    QColor completionVariable() const { return completionVariable_; }
    QColor completionConstant() const { return completionConstant_; }
    QColor completionKeyword() const { return completionKeyword_; }
    // Right-aligned row annotation: the muted base role (the legacy
    // delegate's #94a3b8 is the default disabledText anchor).
    QColor completionAnnotation() const { return disabledText_; }
    bool dark() const { return dark_; }

    // Block-marker colors by dialect marker index. Indices 0 and 1 are the
    // script lifecycle anchors; further indices rotate the init hue.
    Q_INVOKABLE QColor markerAccent(int index) const;
    Q_INVOKABLE QColor markerLine(int index) const;

signals:
    void paletteChanged();

private:
    void setInput(QColor& target, const QColor& color);
    void recompute();

    QColor text_;
    QColor secondaryText_;
    QColor disabledText_;
    QColor surface_;
    QColor workspace_;
    QColor border_;
    QColor selection_;
    QColor selectionAccent_;
    QColor error_;
    QColor errorText_;
    QColor warning_;
    QColor warningText_;
    QColor success_;
    QColor hover_;
    QColor itemHover_;

    QColor keyword_;
    QColor string_;
    QColor number_;
    QColor preprocessor_;
    QColor functionCall_;
    QColor namespaceType_;
    QColor semanticClass_;
    QColor semanticFunction_;
    QColor semanticEnumConstant_;
    QColor emphasizedCall_;
    QColor comment_;
    QColor currentLine_;
    QColor occurrence_;
    QColor errorLine_;
    QColor gutterCurrent_;
    QColor completionFunction_;
    QColor completionClass_;
    QColor completionVariable_;
    QColor completionConstant_;
    QColor completionKeyword_;
    bool dark_ = false;
};
