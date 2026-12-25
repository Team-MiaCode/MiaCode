#include "core/chart/document/SimaiDocument.h"

#include <algorithm>

#include <QRegularExpression>
#include <QStringList>

namespace {

constexpr QLatin1StringView kBookmarksFieldKey{"miacode_bookmarks"};
const QRegularExpression kFieldHeaderRe(QStringLiteral(R"((?m)^[^\S\r\n]*&([^\r\n=]+)=)"));

// Headers are rare in a large chart. Search for '&' in bulk and run the
// original grammar only at a possible line start. Validate UTF-16 once, as
// globalMatch did, so a match never rescans the entire remaining document.
QVector<SimaiRawField> scanFields(QStringView text, qsizetype* preambleLength = nullptr)
{
    QVector<SimaiRawField> fields;
    if (!text.isValidUtf16()) return fields;

    qsizetype valueStart = 0;
    const auto finishValue = [&](qsizetype end) {
        // Preserve whitespace at the start of each value, trim only the tail.
        while (end > valueStart && text.at(end - 1).isSpace()) --end;
        fields.last().value = text.mid(valueStart, end - valueStart).toString();
    };
    qsizetype pos = 0;
    while ((pos = text.indexOf(QLatin1Char('&'), pos)) >= 0) {
        qsizetype start = pos++;
        while (start > 0 && text.at(start - 1) != QLatin1Char('\n')
               && text.at(start - 1).isSpace()) --start;
        if (start > 0 && text.at(start - 1) != QLatin1Char('\n')) continue;
        const auto match = kFieldHeaderRe.matchView(
            text, start, QRegularExpression::NormalMatch,
            QRegularExpression::AnchorAtOffsetMatchOption
                | QRegularExpression::DontCheckSubjectStringMatchOption);
        if (!match.hasMatch()) continue;
        if (!fields.isEmpty()) finishValue(start);
        else if (preambleLength) *preambleLength = start;
        fields.append(SimaiRawField{match.captured(1), {}});
        pos = valueStart = match.capturedEnd();
    }
    if (!fields.isEmpty()) finishValue(text.size());
    return fields;
}

bool parseDifficultySuffix(const QString& key, QString* prefix, int* id)
{
    if (prefix == nullptr || id == nullptr) {
        return false;
    }
    const int underscore = key.lastIndexOf('_');
    if (underscore <= 0 || underscore + 1 >= key.size()) {
        return false;
    }
    bool ok = false;
    const int value = key.mid(underscore + 1).toInt(&ok);
    if (!ok || !SimaiDocument::isDifficultyId(value)) {
        return false;
    }
    *prefix = key.left(underscore);
    *id = value;
    return true;
}

QString serializeField(const QString& key, const QString& value)
{
    return QString("&%1=%2").arg(key, value);
}

// True for keys that fromText() routes into dedicated document slots
// (and that have their own editor widgets). Such keys must never live in
// the free-form extraFields list, or they would serialize as a duplicate
// line alongside the model-owned one.
bool isReservedMetadataKey(const QString& key)
{
    if (key.compare(QLatin1String("clock_count"), Qt::CaseInsensitive) == 0
        || key == QLatin1String("title") || key == QLatin1String("artist")
        || key == QLatin1String("first") || key == QLatin1String("des")
        || key == QLatin1String("video") || key == kBookmarksFieldKey) {
        return true;
    }
    QString prefix;
    int id = 0;
    if (parseDifficultySuffix(key, &prefix, &id)) {
        return prefix == QLatin1String("lv") || prefix == QLatin1String("des")
            || prefix == QLatin1String("inote");
    }
    return false;
}

// Simai metadata fields that strict third-party players parse as a number
// (e.g. MajdataPlay does `double.Parse` on them). A *bare* `&key=` with an
// empty value crashes those parsers, and unlike `&first` these have no
// meaningful 0 default — an empty `&wholebpm`/`&pvstart`/`&pvlen` simply means
// "unset". So on save we drop the empty line entirely rather than emit a
// value the user never set or a `0` that would lie. (`&first` is handled
// separately: it always serializes, empty → `&first=0`; `&clock_count` is
// always materialized to a concrete value upstream.)
bool isDroppableWhenEmptyNumericField(const QString& key)
{
    return key.compare(QLatin1String("wholebpm"), Qt::CaseInsensitive) == 0
        || key.compare(QLatin1String("pvstart"), Qt::CaseInsensitive) == 0
        || key.compare(QLatin1String("pvlen"), Qt::CaseInsensitive) == 0;
}

}  // namespace

SimaiDocument SimaiDocument::createEmpty()
{
    SimaiDocument doc;
    doc.title = QString();
    doc.artist = QString();
    doc.first = QString();
    doc.designer = QString();
    ensureDefaultClockCount(&doc.extraFields);
    return doc;
}

SimaiDocument SimaiDocument::fromText(const QString& text)
{
    // NOTE: start from a plain document, NOT createEmpty(): createEmpty() seeds a
    // default &clock_count=4, and if the parsed text also carries its own
    // &clock_count= the two would stack into a duplicate (and grow on every
    // load/save round-trip). The single ensureDefaultClockCount() below
    // materializes the default exactly once, after the file's own fields land.
    SimaiDocument doc;
    qsizetype preambleLength = 0;
    const QVector<SimaiRawField> fields = scanFields(text, &preambleLength);
    if (fields.isEmpty()) {
        if (!QStringView(text).trimmed().isEmpty()) {
            SimaiDifficultyData& master = doc.ensureDifficulty(5);
            master.chart = text;
        }
        ensureDefaultClockCount(&doc.extraFields);
        return doc;
    }

    doc.preamble_ = text.left(preambleLength);
    for (const SimaiRawField& field : fields) {
        if (field.key == "title") {
            doc.title = field.value;
            continue;
        }
        if (field.key == "artist") {
            doc.artist = field.value;
            continue;
        }
        if (field.key == "first") {
            doc.first = field.value;
            continue;
        }
        if (field.key == "des") {
            doc.designer = field.value;
            continue;
        }
        if (field.key == "video") {
            // Phase 4 — optional video-background path. Stored verbatim
            // (typically a relative filename next to the chart file);
            // path resolution to absolute filesystem location happens at
            // chart-load time in the calling code.
            doc.videoPath = field.value;
            continue;
        }
        if (field.key == kBookmarksFieldKey) {
            // Obsolete dev-only bookmark payload. It is hidden from the
            // free-form metadata editor and intentionally not persisted.
            continue;
        }

        QString prefix;
        int id = 0;
        if (parseDifficultySuffix(field.key, &prefix, &id)) {
            if (prefix == "lv") {
                doc.ensureDifficulty(id).level = field.value;
                continue;
            }
            if (prefix == "des") {
                doc.setDesignerForSlot(id, field.value);
                continue;
            }
            if (prefix == "inote") {
                doc.ensureDifficulty(id).chart = field.value;
                continue;
            }
        }

        doc.extraFields.append(field);
    }
    ensureDefaultClockCount(&doc.extraFields);

    return doc;
}

QVector<SimaiRawField> SimaiDocument::parseRawFields(const QString& text, bool prefixDummyIfNeeded)
{
    if (prefixDummyIfNeeded && !QStringView(text).trimmed().isEmpty()) {
        static const QRegularExpression startsWithField(QStringLiteral(R"(\A\s*&[^\r\n=]+=)"));
        if (!startsWithField.match(text).hasMatch()) {
            return scanFields(QStringLiteral("&dummy=") + text);
        }
    }
    return scanFields(text);
}

QVector<SimaiPropertyIssue> SimaiDocument::invalidPropertyLineNumbers(const QString& text)
{
    QVector<SimaiPropertyIssue> issues;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
        QString line = lines.at(lineIndex);
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
        static const QRegularExpression nonSpace(QStringLiteral("\\S"));
        const int firstNonSpace = line.indexOf(nonSpace);
        if (firstNonSpace < 0) {
            continue;
        }
        if (line.at(firstNonSpace) != QLatin1Char('&')) {
            issues.append({lineIndex + 1, firstNonSpace + 1,
                           qMax(firstNonSpace + 1, static_cast<int>(line.size())),
                           QStringLiteral("invalid_property")});
            continue;
        }
        const int equals = line.indexOf(QLatin1Char('='), firstNonSpace + 1);
        const QString key = equals >= 0
            ? line.mid(firstNonSpace + 1, equals - firstNonSpace - 1).trimmed()
            : QString();
        if (equals <= firstNonSpace + 1 || key.isEmpty()) {
            issues.append({lineIndex + 1, firstNonSpace + 1,
                           qMax(firstNonSpace + 1, static_cast<int>(line.size())),
                           QStringLiteral("invalid_property")});
        }
    }
    return issues;
}

QVector<SimaiRawField> SimaiDocument::parseUnmanagedFields(const QString& text, bool prefixDummyIfNeeded)
{
    const QVector<SimaiRawField> all = parseRawFields(text, prefixDummyIfNeeded);
    QVector<SimaiRawField> unmanaged;
    unmanaged.reserve(all.size());
    for (const SimaiRawField& field : all) {
        if (isReservedMetadataKey(field.key)) {
            continue;
        }
        unmanaged.append(field);
    }
    return unmanaged;
}

QString SimaiDocument::serializeRawFields(const QVector<SimaiRawField>& fields)
{
    QStringList blocks;
    blocks.reserve(fields.size());
    for (const SimaiRawField& field : fields) {
        if (field.key.isEmpty()) {
            continue;
        }
        blocks.append(serializeField(field.key, field.value));
    }
    return blocks.join('\n');
}

bool SimaiDocument::ensureDefaultClockCount(QVector<SimaiRawField>* fields)
{
    if (fields == nullptr) {
        return false;
    }
    // Keep the first clock_count and drop any strays. This both materializes the
    // default (when none is present) and self-heals documents that already
    // accumulated duplicate &clock_count= lines from earlier round-trips.
    bool found = false;
    bool mutated = false;
    for (int i = 0; i < fields->size();) {
        if (fields->at(i).key.compare(QStringLiteral("clock_count"), Qt::CaseInsensitive) == 0) {
            if (found) {
                fields->removeAt(i);
                mutated = true;
                continue;
            }
            found = true;
        }
        ++i;
    }
    if (!found) {
        fields->append(SimaiRawField{QStringLiteral("clock_count"), QStringLiteral("4")});
        mutated = true;
    }
    return mutated;
}

bool SimaiDocument::isDifficultyId(int id)
{
    return id >= 1 && id <= 7;
}

QString SimaiDocument::difficultyName(int id)
{
    switch (id) {
    case 1:
        return "Easy";
    case 2:
        return "Basic";
    case 3:
        return "Advanced";
    case 4:
        return "Expert";
    case 5:
        return "Master";
    case 6:
        return "Re:Master";
    case 7:
        return "Utage";
    default:
        return QString("Difficulty %1").arg(id);
    }
}

QString SimaiDocument::difficultyShortName(int id)
{
    switch (id) {
    case 1:
        return "ESY";
    case 2:
        return "BAS";
    case 3:
        return "ADV";
    case 4:
        return "EXP";
    case 5:
        return "MAS";
    case 6:
        return "REM";
    case 7:
        return "UTG";
    default:
        return QString("Difficulty %1").arg(id);
    }
}

QString SimaiDocument::toText() const
{
    // A live recovery snapshot is taken on each edit. Append chart bodies
    // directly to the final string instead of copying them via a field list.
    qsizetype capacity = preamble_.size() + title.size() + artist.size() + first.size()
        + designer.size() + videoPath.size() + 96;
    for (const auto& field : extraFields) capacity += field.key.size() + field.value.size() + 3;
    for (const auto& difficulty : difficulties_) {
        capacity += difficulty.chart.size() + difficulty.level.size() + difficulty.designer.size() + 32;
    }
    for (const auto& name : standaloneDesigners_) capacity += name.size() + 10;
    QString text;
    text.reserve(capacity);
    text.append(preamble_);
    auto appendField = [&](const QString& key, const QString& value) {
        if (text.size() > preamble_.size()) text.append(QLatin1Char('\n'));
        text.append(QLatin1Char('&')).append(key).append(QLatin1Char('=')).append(value);
    };
    appendField("title", title);
    appendField("artist", artist);
    // `&first` must always carry a value strict third-party players can parse
    // as a number — a bare `&first=` crashes MajdataPlay's `double.Parse`. An
    // unset offset means "no offset", whose canonical, lossless encoding is 0.
    appendField("first", first.trimmed().isEmpty() ? QStringLiteral("0") : first);
    if (!designer.isEmpty()) {
        appendField("des", designer);
    }
    if (!videoPath.isEmpty()) {
        // Phase 4 — round-trip the video-background path so saving a
        // chart preserves the &video= field. Mirrors the placement of
        // the parser's `video` handler before the difficulty fields.
        appendField("video", videoPath);
    }

    QVector<SimaiRawField> serializedExtraFields = extraFields;
    ensureDefaultClockCount(&serializedExtraFields);
    for (const SimaiRawField& field : serializedExtraFields) {
        if (field.key.isEmpty()) {
            continue;
        }
        // Strip empty numeric metadata (&wholebpm/&pvstart/&pvlen) on save:
        // a bare `&wholebpm=` etc. has no meaningful 0 default and crashes
        // strict third-party parsers, so drop the line rather than write it.
        if (field.value.trimmed().isEmpty() && isDroppableWhenEmptyNumericField(field.key)) {
            continue;
        }
        appendField(field.key, field.value);
    }

    // Emit real difficulties (full lv/des/inote triple) and chart-less
    // standalone designers (a bare `&des_N`) interleaved in ascending id order
    // so the output stays diff-friendly regardless of which slots are charted.
    QVector<int> allIds;
    allIds.reserve(difficulties_.size() + standaloneDesigners_.size());
    for (auto it = difficulties_.cbegin(); it != difficulties_.cend(); ++it) {
        allIds.append(it.key());
    }
    for (auto it = standaloneDesigners_.cbegin(); it != standaloneDesigners_.cend(); ++it) {
        allIds.append(it.key());
    }
    std::sort(allIds.begin(), allIds.end());
    allIds.erase(std::unique(allIds.begin(), allIds.end()), allIds.end());
    for (int id : allIds) {
        const QString suffix = QString::number(id);
        auto difficultyIt = difficulties_.constFind(id);
        if (difficultyIt != difficulties_.cend()) {
            const SimaiDifficultyData& difficultyData = difficultyIt.value();
            appendField("lv_" + suffix, difficultyData.level);
            appendField("des_" + suffix, difficultyData.designer);
            appendField("inote_" + suffix, difficultyData.chart);
            continue;
        }
        appendField("des_" + suffix, standaloneDesigners_.value(id));
    }

    return text;
}

QVector<int> SimaiDocument::difficultyIds() const
{
    QVector<int> ids;
    ids.reserve(difficulties_.size());
    for (auto it = difficulties_.cbegin(); it != difficulties_.cend(); ++it) {
        ids.append(it.key());
    }
    return ids;
}

SimaiDifficultyData* SimaiDocument::difficulty(int id)
{
    auto it = difficulties_.find(id);
    if (it == difficulties_.end()) {
        return nullptr;
    }
    return &it.value();
}

const SimaiDifficultyData* SimaiDocument::difficulty(int id) const
{
    auto it = difficulties_.constFind(id);
    if (it == difficulties_.cend()) {
        return nullptr;
    }
    return &it.value();
}

SimaiDifficultyData& SimaiDocument::ensureDifficulty(int id)
{
    SimaiDifficultyData& difficultyData = difficulties_[id];
    difficultyData.id = id;
    // Materializing a slot transfers its designer, including when &des_N
    // precedes an explicitly empty &lv_N / &inote_N during parsing.
    if (standaloneDesigners_.contains(id)) {
        difficultyData.designer = standaloneDesigners_.take(id);
    }
    return difficultyData;
}

void SimaiDocument::removeDifficulty(int id)
{
    difficulties_.remove(id);
}

QString SimaiDocument::designerForSlot(int id) const
{
    if (const SimaiDifficultyData* difficultyData = difficulty(id); difficultyData != nullptr) {
        return difficultyData->designer;
    }
    return standaloneDesigners_.value(id);
}

QString SimaiDocument::effectiveDesignerForSlot(int id) const
{
    const QString slotDesigner = designerForSlot(id);
    return slotDesigner.trimmed().isEmpty() ? designer : slotDesigner;
}

void SimaiDocument::setDesignerForSlot(int id, const QString& name)
{
    if (!isDifficultyId(id)) {
        return;
    }
    if (SimaiDifficultyData* difficultyData = difficulty(id); difficultyData != nullptr) {
        // A charted difficulty owns its own designer; never create a
        // standalone entry that would duplicate the `&des_N` line.
        difficultyData->designer = name;
        return;
    }
    if (name.isEmpty()) {
        standaloneDesigners_.remove(id);
        return;
    }
    standaloneDesigners_[id] = name;
}

QVector<int> SimaiDocument::standaloneDesignerIds() const
{
    QVector<int> ids;
    ids.reserve(standaloneDesigners_.size());
    for (auto it = standaloneDesigners_.cbegin(); it != standaloneDesigners_.cend(); ++it) {
        ids.append(it.key());
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

QVector<QPair<int, QString>> SimaiDocument::perDifficultyDesigners() const
{
    QVector<int> ids;
    ids.reserve(difficulties_.size() + standaloneDesigners_.size());
    for (auto it = difficulties_.cbegin(); it != difficulties_.cend(); ++it) {
        ids.append(it.key());
    }
    for (auto it = standaloneDesigners_.cbegin(); it != standaloneDesigners_.cend(); ++it) {
        ids.append(it.key());
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    QVector<QPair<int, QString>> result;
    result.reserve(ids.size());
    for (int id : ids) {
        result.append(qMakePair(id, designerForSlot(id)));
    }
    return result;
}

bool SimaiDocument::inferUnifiedDesignerDefault() const
{
    // Policy: never auto-enable. Even when isUnifiedDesignerTriviallySafe()
    // would return true (e.g. a brand-new chart, or a project whose every
    // &des_N already matches &des verbatim), we still default OFF — the
    // user has to opt in via the checkbox. This keeps the feature
    // discoverable rather than letting it appear "already enabled" on
    // load, which previously led to confusion when a user added a new
    // difficulty and saw the seeded designer name appear "by itself".
    return false;
}

bool SimaiDocument::isUnifiedDesignerTriviallySafe() const
{
    // True when every existing &des / &des_N already agrees. Includes the
    // brand-new-project case (no difficulties, empty top &des). Any
    // disagreement, *including* a blank &des_N when top &des has a
    // value, returns false.
    //
    // Examples:
    //   &des="X", no difficulties                       → true
    //   &des="X", &des_5="X", &des_6="X"                → true
    //   &des="",  &des_5="",  &des_6=""                 → true  (new project)
    //   &des="X", &des_5="",  &des_6="X"                → false (5 disagrees)
    //   &des="",  &des_5="X"                            → false (5 disagrees)
    //   &des="X", &des_5="X", &des_6="Y"                → false (6 disagrees)
    //
    // Currently not wired to document loading. Preserved for a future
    // suggestion-style UI that might prompt the user "this project looks
    // unified, enable the option?" after the v1 behavior is understood.
    for (auto it = difficulties_.cbegin(); it != difficulties_.cend(); ++it) {
        if (it.value().designer != designer) {
            return false;
        }
    }
    // Chart-less `&des_N` names must agree too, or the project isn't unified.
    for (auto it = standaloneDesigners_.cbegin(); it != standaloneDesigners_.cend(); ++it) {
        if (it.value() != designer) {
            return false;
        }
    }
    return true;
}
