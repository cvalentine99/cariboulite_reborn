#include "Cariboulite.hpp"
#include "cariboulite_config_default.h"

#include <SoapySDR/Logger.hpp>
#include <mutex>
#include <cstddef>

std::mutex SoapyCaribouliteSession::sessionMutex;
size_t SoapyCaribouliteSession::sessionCount = 0;
sys_st SoapyCaribouliteSession::sys = {0};
int SoapyCaribouliteSession::initResult = -1;

//========================================================
SoapyCaribouliteSession::SoapyCaribouliteSession(void)
{
    std::lock_guard<std::mutex> lock(sessionMutex);
    SoapySDR_logf(SOAPY_SDR_INFO, "SoapyCaribouliteSession, sessionCount: %ld", sessionCount);
    if (sessionCount == 0)
    {
        CARIBOULITE_CONFIG_DEFAULT(temp);
        memcpy(&sys, &temp, sizeof(sys_st));

		sys.force_fpga_reprogramming = false;
        cariboulite_set_log_level(cariboulite_log_level_info);
        // this runs when the plugin is loaded, also for programs that use another
        // radio, so only note the result: opening the device reports it
        initResult = cariboulite_init_driver(&sys, NULL);
        if (initResult != 0)
        {
            SoapySDR::logf(SOAPY_SDR_ERROR, "cariboulite_init_driver() failed (%d)", initResult);
        }
    }
    sessionCount++;
}

//========================================================
SoapyCaribouliteSession::~SoapyCaribouliteSession(void)
{
    std::lock_guard<std::mutex> lock(sessionMutex);
    //SoapySDR_logf(SOAPY_SDR_INFO, "~SoapyCaribouliteSession, sessionCount: %ld", sessionCount);
    sessionCount--;
    // a failed init has already released what it took
    if (sessionCount == 0 && initResult == 0)
    {
        cariboulite_release_driver(&sys);
    }
    //SoapySDR_logf(SOAPY_SDR_INFO, "~SoapyCaribouliteSession CaribouLite released");
}
