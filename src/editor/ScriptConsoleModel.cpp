#include "ScriptConsoleModel.h"

#include <algorithm>
#include <iterator>
#include <utility>

ScriptConsoleModel::ScriptConsoleModel(int limit, QObject* parent)
    : QAbstractListModel(parent)
    , limit_(std::max(1, limit)) {}

const ScriptConsoleModel::Line* ScriptConsoleModel::at(int row) const {
    if (row < 0 || row >= count()) {
        return nullptr;
    }
    return &lines_[static_cast<size_t>(row)];
}

void ScriptConsoleModel::append(std::vector<Line> lines) {
    if (lines.empty()) {
        return;
    }
    // Rows that would be trimmed right away are never inserted.
    if (static_cast<int>(lines.size()) > limit_) {
        lines.erase(lines.begin(), lines.end() - limit_);
    }
    const int first = count();
    beginInsertRows(QModelIndex(), first, first + static_cast<int>(lines.size()) - 1);
    std::move(lines.begin(), lines.end(), std::back_inserter(lines_));
    endInsertRows();
    const int excess = count() - limit_;
    if (excess > 0) {
        beginRemoveRows(QModelIndex(), 0, excess - 1);
        lines_.erase(lines_.begin(), lines_.begin() + excess);
        endRemoveRows();
    }
    emit countChanged();
}

void ScriptConsoleModel::clear() {
    if (lines_.empty()) {
        return;
    }
    beginResetModel();
    lines_.clear();
    endResetModel();
    emit countChanged();
}

int ScriptConsoleModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : count();
}

QVariant ScriptConsoleModel::data(const QModelIndex& index, int role) const {
    const Line* line = index.isValid() ? at(index.row()) : nullptr;
    if (!line) {
        return {};
    }
    switch (role) {
    case Qt::DisplayRole:
    case TextRole:
        return line->text;
    case StyleRole:
        return line->style;
    case LineRole:
        return line->line;
    default:
        return {};
    }
}

QHash<int, QByteArray> ScriptConsoleModel::roleNames() const {
    return {{TextRole, "text"}, {StyleRole, "style"}, {LineRole, "line"}};
}
