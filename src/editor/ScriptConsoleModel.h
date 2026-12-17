#pragma once

#include <QAbstractListModel>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <deque>
#include <string>
#include <vector>

// Bounded script console lines for ScriptEditorView (Minu-Park/Playground#1053
// P4c2). Appends and trims are incremental row inserts and removals, so a
// build log of n lines costs O(n) model work regardless of the bound.
// Roles: text, style ("normal", "success", "warning", "error", "command"),
// line (referenced 1-based script line, or 0). GUI thread only.
class ScriptConsoleModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by ScriptEditorModel")
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    struct Line {
        QString text;
        QString style;
        int line = 0;
        std::string documentId;  // the build's document, for click-to-source
    };
    enum Role { TextRole = Qt::UserRole + 1, StyleRole, LineRole };

    explicit ScriptConsoleModel(int limit, QObject* parent = nullptr);

    int count() const { return static_cast<int>(lines_.size()); }
    const Line* at(int row) const;
    // Appends `lines` (one row insertion), then drops the oldest rows
    // beyond the limit (one row removal).
    void append(std::vector<Line> lines);
    void clear();

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();

private:
    int limit_;
    std::deque<Line> lines_;
};
