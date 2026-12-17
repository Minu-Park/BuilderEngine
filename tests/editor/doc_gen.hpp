#pragma once

#include <QString>
#include <QStringList>

// Deterministic C++-like processing script of `lines` logical lines with
// nested indentation, comments, lifecycle blocks and long wrapping lines.
inline QString generateDocument(int lines) {
    QStringList out;
    out.reserve(lines);
    out << QStringLiteral("@init") << QStringLiteral("    int counter = 0;") << QStringLiteral("@endinit");
    int i = 0;
    while (out.size() < lines) {
        const QString n = QString::number(i);
        out << QStringLiteral("// Stage %1: process the frame region and accumulate statistics").arg(n);
        out << QStringLiteral("for (int y%1 = 0; y%1 < frame.height(); ++y%1) {").arg(n);
        out << QStringLiteral("    const float* row%1 = frame.row<float>(y%1);").arg(n);
        out << QStringLiteral("    if (row%1[0] > 0.5f) {").arg(n);
        out << QStringLiteral("        double value%1 = std::clamp(static_cast<double>(row%1[1]) * 1.25 + counter, 0.0, 255.0); "
                              "show(\"stage %1\", value%1); /* long line that wraps in a narrow editor viewport */").arg(n);
        out << QStringLiteral("        counter += %1;").arg(i % 7);
        out << QStringLiteral("    }");
        out << QStringLiteral("}");
        ++i;
    }
    while (out.size() > lines) {
        out.removeLast();
    }
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
