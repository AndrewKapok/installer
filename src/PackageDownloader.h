#pragma once

#include <aria2/aria2.h>

#include <filesystem>
#include <string>

class PackageDownloader
{
public:
    PackageDownloader();
    ~PackageDownloader();

    PackageDownloader(const PackageDownloader&) = delete;
    PackageDownloader& operator=(const PackageDownloader&) = delete;

    bool Download(const std::string& url, const std::filesystem::path& destination);

private:
    aria2::Session* m_session = nullptr;
    bool m_libraryInitialized = false;
};
