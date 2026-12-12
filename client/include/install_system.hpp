#pragma once
#include "install_transaction.hpp"
#include "install_check.hpp"
#include "device.hpp"
#include "api.hpp"
namespace sv {
InstallReport installSd(const Api& api,const Json& job,const User& user,
                        const InstallProgress& progress,const string& taskId);
inline Journal installationRecord(){return Journal(home+"/install-status");}
}
