#include "Session.h"

#include <string>

#include "win32/Win32Util.h"

Session LoadSession(const Path& file) {
    std::string text;
    if (!win32::ReadWholeFile(file, text)) return {};
    return ParseSession(text);
}

void SaveSession(const Path& file, const Session& s) { (void)win32::WriteFileAtomic(file, SerializeSession(s)); }
