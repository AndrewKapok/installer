#include "PackageDownloader.h"

#include <iostream>
#include <stdexcept>
#include <vector>

PackageDownloader::PackageDownloader()
{
    if (aria2::libraryInit() != 0)
    {
        throw std::runtime_error("libaria2 initialization failed");
    }
    m_libraryInitialized = true;

    aria2::SessionConfig config;
    config.useSignalHandler = false;
    m_session = aria2::sessionNew(aria2::KeyVals(), config);
    if (m_session == nullptr)
    {
        aria2::libraryDeinit();
        m_libraryInitialized = false;
        throw std::runtime_error("libaria2 session creation failed");
    }
}

PackageDownloader::~PackageDownloader()
{
    if (m_session != nullptr)
    {
        aria2::sessionFinal(m_session);
    }
    if (m_libraryInitialized)
    {
        aria2::libraryDeinit();
    }
}

bool PackageDownloader::Download(const std::string& url, const std::filesystem::path& destination)
{
    const auto outputPath = std::filesystem::absolute(destination);
    std::filesystem::create_directories(outputPath.parent_path());

    aria2::KeyVals options;
    options.emplace_back("dir", outputPath.parent_path().u8string());
    options.emplace_back("out", outputPath.filename().u8string());
    options.emplace_back("file-allocation", "none");
    options.emplace_back("allow-overwrite", "true");
    options.emplace_back("auto-file-renaming", "false");
    options.emplace_back("continue", "false");
    options.emplace_back("split", "8");
    options.emplace_back("max-connection-per-server", "8");

    if (aria2::addUri(m_session, nullptr, std::vector<std::string>{url}, options) < 0)
    {
        throw std::runtime_error("libaria2 could not queue the installer URL");
    }

    int result = 1;
    while (result == 1)
    {
        result = aria2::run(m_session, aria2::RUN_ONCE);
        if (result < 0)
        {
            throw std::runtime_error("libaria2 download failed");
        }

        for (const auto& gid : aria2::getActiveDownload(m_session))
        {
            aria2::DownloadHandle* handle = aria2::getDownloadHandle(m_session, gid);
            if (handle != nullptr)
            {
                std::cout << handle->getCompletedLength() << ' '
                          << handle->getTotalLength() << '\n' << std::flush;
                aria2::deleteDownloadHandle(handle);
            }
        }
    }

    const int finalResult = aria2::sessionFinal(m_session);
    m_session = nullptr;
    if (finalResult != 0)
    {
        throw std::runtime_error("libaria2 reported an installer download error");
    }
    return std::filesystem::exists(outputPath);
}
