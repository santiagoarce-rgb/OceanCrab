#pragma once
// The launcher's History page: the story of SpongeBob's Truth or Square on the
// PSP (from "Historia, desarrollo, recepción y legado de SpongeBob's Truth or
// Square en PSP", Ocean Crab's own research), in chapters.
//
// A paragraph is plain text, except:
//   "> ..."   a quotation           "- ..."   a list item
//   "# ..."   a small heading       "@dates" / "@platforms" / "@scores" / "@making"   a table

#include <vector>

namespace oceancrab {

struct HistoryChapter {
    const char *title;
    std::vector<const char *> paragraphs;
};

const std::vector<HistoryChapter> &history_chapters();

struct HistoryTable {
    std::vector<const char *> header;
    std::vector<std::vector<const char *>> rows;
};
// "@dates", "@platforms", "@scores", "@making"; null when unknown.
const HistoryTable *history_table(const char *name);

}  // namespace oceancrab
