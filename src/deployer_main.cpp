#include "DeploymentManager.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
std::wstring GetNasRootFromEnvironment()
{
    constexpr wchar_t variableName[] = L"WINGET_DEPLOYER_NAS_ROOT";
    const DWORD required = GetEnvironmentVariableW(variableName, nullptr, 0);
    if (required == 0)
    {
        return {};
    }

    std::vector<wchar_t> value(required);
    const DWORD length = GetEnvironmentVariableW(
        variableName, value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 || length >= value.size())
    {
        throw std::runtime_error("could not read WINGET_DEPLOYER_NAS_ROOT");
    }
    return std::wstring(value.data(), length);
}

void PrintUsage()
{
    std::wcout
        << L"Usage: winget-deployer [--mode all|install|uninstall|update] "
           L"[--nas-root \\\\server\\share] [--delete-edge-bookmarks]\n"
        << L"Default mode: all\n"
        << L"Set WINGET_DEPLOYER_NAS_ROOT or provide --nas-root.\n"
        << L"Edge bookmarks are preserved unless --delete-edge-bookmarks is specified.\n";
}
}

int wmain(int argc, wchar_t* argv[])
{
    DeploymentOptions options;
    bool nasRootSpecified = false;

    try
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring argument = argv[i];
            if (argument == L"--help" || argument == L"-h")
            {
                PrintUsage();
                return 0;
            }
            if (argument == L"--delete-edge-bookmarks")
            {
                options.deleteEdgeBookmarks = true;
                continue;
            }
            if (argument == L"--mode" || argument == L"--nas-root")
            {
                if (i + 1 >= argc)
                {
                    throw std::invalid_argument("missing value for command-line option");
                }

                const std::wstring value = argv[++i];
                if (argument == L"--mode")
                {
                    options.mode = value;
                }
                else
                {
                    options.nasRoot = value;
                    nasRootSpecified = true;
                }
                continue;
            }

            throw std::invalid_argument("unknown command-line option");
        }

        std::transform(options.mode.begin(), options.mode.end(), options.mode.begin(),
                       [](wchar_t character) {
                           return static_cast<wchar_t>(towlower(character));
                       });
        if (options.mode != L"all" && options.mode != L"install" &&
            options.mode != L"uninstall" && options.mode != L"update")
        {
            throw std::invalid_argument("mode must be all, install, uninstall, or update");
        }

        if (!nasRootSpecified)
        {
            options.nasRoot = GetNasRootFromEnvironment();
        }
        if (options.nasRoot.empty())
        {
            throw std::invalid_argument(
                "set WINGET_DEPLOYER_NAS_ROOT or provide --nas-root");
        }

        if (!IsProcessElevated())
        {
            return RelaunchElevated(argc, argv);
        }

        return RunDeployment(options);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Deployment failed: " << error.what() << '\n';
        return 1;
    }
}
