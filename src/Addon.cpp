#include "Client.h"

#include <kodi/AddonBase.h>

#include <mutex>

class ATTR_DLL_LOCAL NotocoAddon : public kodi::addon::CAddonBase
{
public:
  ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl) override
  {
    if (!instance.IsType(ADDON_INSTANCE_PVR))
      return ADDON_STATUS_UNKNOWN;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_client = new notoco::Client(instance);
    hdl = m_client;
    return ADDON_STATUS_OK;
  }

  void DestroyInstance(const kodi::addon::IInstanceInfo&, const KODI_ADDON_INSTANCE_HDL hdl) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (hdl == m_client)
      m_client = nullptr;
  }

  // Kodi passes every setting after a save: the client applies the changed ones at once
  ADDON_STATUS SetSetting(const std::string& name, const kodi::addon::CSettingValue& value) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_client ? m_client->ApplySetting(name, value) : ADDON_STATUS_OK;
  }

private:
  std::mutex m_mutex;
  notoco::Client* m_client = nullptr;
};

ADDONCREATOR(NotocoAddon)
