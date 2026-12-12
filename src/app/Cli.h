// WSA-Next © 2026 Marek Wesołowski - wesmar
// Command-line mode: any argument on the command line selects it. Always English (scripts parse it).
#pragma once
#include <string>
#include <vector>

namespace WN::Cli {

// Exit codes (documented in --help).
enum Exit : int { kOk = 0, kFailed = 1, kUsage = 2, kUnavailable = 3, kCanceled = 4, kRestart = 5 };

int Run(int argc, wchar_t** argv);

// The --help content as rows, so that the console and the GUI (Help > Command line) can each lay
// it out for their own width: a command in one column, its description wrapped beside it.
struct HelpRow {
    enum class Kind { Title, Heading, Command, Text };
    Kind kind;
    std::wstring command;  // Command: the command with its arguments
    std::wstring text;     // the description of a Command, or the line itself
};
std::vector<HelpRow> HelpRows();

// The help laid out for `width` columns. With `color`, VT colours: commands in Android green,
// their arguments dimmer, headings bold. The column of the descriptions stays the same at any
// width, the descriptions are justified; a command too long for its column gets its description
// on the lines below.
std::wstring HelpText(int width = 100, bool color = false);

// Manifest URL for a --source value: local, mirror, github or a URL.
std::wstring SourceUrl(const std::wstring& source);

}  // namespace WN::Cli
