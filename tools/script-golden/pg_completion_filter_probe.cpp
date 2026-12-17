// Generator-only probe: the PG ScriptLanguageService installs its generated
// -name completion filter into a private member of the CE base class, with no
// public accessor. This TU widens access so the golden generator can record
// the filter verdicts for representative tokens. Access specifiers do not
// change layout or mangling, and every other TU compiles the original
// headers unchanged.
#define private protected
#include "Script/Language/ScriptLanguageService.h"
#undef private

#include <QString>

namespace {

class CompletionFilterProbe final : public ScriptLanguageService {
public:
    bool keeps(const QString& completionText) {
        return !_completionFilter || _completionFilter(completionText);
    }
};

} // namespace

bool pgCompletionFilterKeeps(const char* completionTextUtf8)
{
    static CompletionFilterProbe probe;
    return probe.keeps(QString::fromUtf8(completionTextUtf8));
}
