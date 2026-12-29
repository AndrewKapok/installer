#include "PackageDownloader.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <windows.h>

namespace
{
std::string ToUtf8(std::wstring_view value)
{
    const int inputLength = static_cast<int>(value.size());
    const int outputLength = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), inputLength, nullptr, 0, nullptr, nullptr);
    if (outputLength <= 0)
    {
        throw std::runtime_error("invalid Unicode installer URL");
    }

    std::string result(static_cast<std::size_t>(outputLength), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), inputLength,
            result.data(), outputLength, nullptr, nullptr) != outputLength)
    {
        throw std::runtime_error("failed to convert installer URL to UTF-8");
    }
    return result;
}
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 3)
    {
        std::wcerr << L"Usage: winget-aria2-helper <installer-url> <output-file>\n";
        return 2;
    }

    try
    {
        PackageDownloader downloader;
        if (!downloader.Download(ToUtf8(argv[1]), std::filesystem::path(argv[2])))
        {
            std::cerr << "Installer download did not produce an output file.\n";
            return 1;
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "libaria2 download error: " << error.what() << '\n';
        return 1;
    }
}
