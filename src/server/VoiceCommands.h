#pragma once

namespace svc::server {

class ServerVoiceManager;
class VoiceForms;

void registerVoiceCommands(ServerVoiceManager& manager, VoiceForms& forms);

} // namespace svc::server
