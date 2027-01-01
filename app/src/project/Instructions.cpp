#include "project/Instructions.h"

#include "PathText.h"
#include "project/SafeFile.h"

#include <system_error>

namespace fs = std::filesystem;

namespace
{
const char* const kInstructionsFile = "CLAUDE.md";

// Where <root>/CLAUDE.md leads. A link must stay inside the project, because
// the folder may come from someone else.
bool resolveInstructions(const fs::path& root, safefile::Place& place, std::string& error)
{
    fs::path real;
    if (!safefile::resolveInside(root, kInstructionsFile, real, error))
        return false;
    place = {real.parent_path(), real.filename()};
    return true;
}
} // namespace

fs::path instructionsPath(const fs::path& root)
{
    return root / kInstructionsFile;
}

bool loadInstructions(const fs::path& root, std::string& text, std::string& error)
{
    text.clear();
    error.clear();
    if (safefile::kindOf(instructionsPath(root)) == safefile::Kind::Missing)
        return true;
    safefile::Place place;
    return resolveInstructions(root, place, error)
        && safefile::read(place, text, error) != safefile::ReadResult::Failed;
}

bool saveInstructions(const fs::path& root, const std::string& text, std::string& error)
{
    error.clear();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "cannot write instructions: " + pathtext::toUtf8(root) + " is not a folder";
        return false;
    }
    // A linked CLAUDE.md stays a link: the new text replaces its target.
    safefile::Place place;
    return resolveInstructions(root, place, error) && safefile::replace(place, text, error);
}
