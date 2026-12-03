#pragma once
#include "pluginbase.h"

class Plugin : public airunner::PluginBase
{
    ALBERT_PLUGIN
public:
    Plugin() : PluginBase(airunner::Provider::Claude) {}
};
