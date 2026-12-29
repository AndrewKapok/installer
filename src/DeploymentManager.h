#pragma once

#include <string>

struct DeploymentOptions
{
    std::wstring mode = L"all";
    std::wstring nasRoot;
    bool deleteEdgeBookmarks = false;
};

int RunDeployment(const DeploymentOptions& options);
bool IsProcessElevated();
int RelaunchElevated(int argc, wchar_t* argv[]);
