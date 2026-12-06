#include "Hooks.h"
#include "CampaignFixes.h"
#include "LuaSymbols.h"

const char zbr_window_text[] = ZBR_WINDOW_TEXT;
void* pOriginalGSFailure = nullptr;
const char* bad_str = "bad";

namespace hooks {

	namespace functions
	{
		constexpr uintptr_t senderRva = 0x1ED8680;
		constexpr uintptr_t senderCallRva = 0x1ED8C6C;
		constexpr uintptr_t serializeRva = 0x2887EF0;
		constexpr uintptr_t lobbyStateSerializeCallRva = 0x1EE9F67;
		constexpr uintptr_t inviteSerializeCallRva = 0x1E72572;
		constexpr uintptr_t localXuidRva = 0x1EBAD60;
		constexpr uintptr_t infoSendRva = 0x1ED3D20;
		constexpr uintptr_t infoSendCallRva = 0x1ED6488;
		constexpr size_t infoMessageSize = 0x150;
		constexpr size_t infoFirstLobby = 0x10;
		constexpr size_t infoLobbySize = 0xA0;
		constexpr size_t infoHostXuid = 0x08;
		constexpr size_t infoAddress = 0x49;
		constexpr size_t memberSize = 0x518;
		constexpr size_t memberAddressOffset = 0x4ED;
		constexpr size_t ipv4Offset = 0x1E;
		using tLobbySendMemberInfo = bool(__fastcall*)(ControllerIndex_t, NetChanMsgType_e, LobbyModule, netadr_t, uint64_t, void*);
		using tCommonAddrSerialize = void(__fastcall*)(const void*, char*);
		using tLobbySendInfoResponse = bool(__fastcall*)(int, const uint64_t*, int, void*);
		tLobbySendMemberInfo LobbySendMemberInfo = nullptr;
		tCommonAddrSerialize CommonAddrSerialize = nullptr;
		tLobbySendInfoResponse LobbySendInfoResponse = nullptr;
		thread_local uint64_t inviteRecipientXuid = 0;

		void RedactPrivateAddress(char* buffer)
		{
			for (size_t i = 0; i < 5; ++i)
			{
				auto p = reinterpret_cast<unsigned char*>(buffer) + i * 6;
				if (p[0] == 10 || (p[0] == 172 && p[1] >= 16 && p[1] <= 31) ||
					(p[0] == 192 && p[1] == 168) || (p[0] == 169 && p[1] == 254))
				{
					memset(p, 0, 4);
				}
			}
		}

		bool __fastcall hkLobbySendMemberInfo(ControllerIndex_t controller, NetChanMsgType_e channel, LobbyModule module,
			netadr_t address, uint64_t xuid, void* message)
		{
			const auto isLocal = reinterpret_cast<bool(__fastcall*)(uint64_t)>(REBASE(localXuidRva));
			if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == REBASE(senderCallRva) + 5 &&
				message && !isLocal(xuid))
			{
				const bool maskPublicAddress = !Protection::IsFriendByXUIDUncached(xuid);
				if (Protection::IsFriendsOnly && !maskPublicAddress)
				{
					return LobbySendMemberInfo(controller, channel, module, address, xuid, message);
				}

				alignas(8) unsigned char copy[memberSize];
				memcpy(copy, message, sizeof(copy));
				RedactPrivateAddress(reinterpret_cast<char*>(copy) + memberAddressOffset);
				if (maskPublicAddress)
					memset(copy + memberAddressOffset + ipv4Offset, 1, 4);
				return LobbySendMemberInfo(controller, channel, module, address, xuid, copy);
			}
			return LobbySendMemberInfo(controller, channel, module, address, xuid, message);
		}

		void __fastcall hkCommonAddrSerialize(const void* common, char* buffer)
		{
			CommonAddrSerialize(common, buffer);
			const auto returnAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
			const bool invite = returnAddress == REBASE(inviteSerializeCallRva) + 5;
			if (common && buffer &&
				*(reinterpret_cast<const unsigned char*>(common) + 0xB0) &&
				(invite || returnAddress == REBASE(lobbyStateSerializeCallRva) + 5))
			{
				const bool inviteToFriend = invite && Protection::IsFriendByXUIDUncached(inviteRecipientXuid);
				if (Protection::IsFriendsOnly && inviteToFriend)
				{
					return;
				}
				RedactPrivateAddress(buffer);
				const bool maskPublicAddress = invite && !inviteToFriend;
				if (maskPublicAddress)
					memset(buffer + ipv4Offset, 1, 4);
			}
		}

		bool __fastcall hkLobbySendInfoResponse(int controller, const uint64_t* recipients, int count, void* message)
		{
			if (!message ||
				reinterpret_cast<uintptr_t>(_ReturnAddress()) != REBASE(infoSendCallRva) + 5)
				return LobbySendInfoResponse(controller, recipients, count, message);

			const auto isLocal = reinterpret_cast<bool(__fastcall*)(uint64_t)>(REBASE(localXuidRva));

			if (!recipients || count <= 0)
			{
				return LobbySendInfoResponse(controller, recipients, count, message);
			}
			if (count == 1 && isLocal(recipients[0]))
			{
				return LobbySendInfoResponse(controller, recipients, count, message);
			}

			const bool sharePublicAddress = count == 1 && Protection::IsFriendByXUIDUncached(recipients[0]);
			if (Protection::IsFriendsOnly && sharePublicAddress)
			{
				return LobbySendInfoResponse(controller, recipients, count, message);
			}
			alignas(8) unsigned char copy[infoMessageSize];
			memcpy(copy, message, sizeof(copy));
			for (size_t i = 0; i < 2; ++i)
			{
				auto lobby = copy + infoFirstLobby + i * infoLobbySize;
				uint64_t hostXuid;
				memcpy(&hostXuid, lobby + infoHostXuid, sizeof(hostXuid));
				if (!lobby[0] || !isLocal(hostXuid)) continue;
				auto address = reinterpret_cast<char*>(lobby + infoAddress);
				RedactPrivateAddress(address);
				if (!sharePublicAddress)
					memset(address + ipv4Offset, 1, 4);
			}
			return LobbySendInfoResponse(controller, recipients, count, copy);
		}

		bool MatchesIpPrivacyCall(uintptr_t site, uintptr_t target)
		{
			const auto p = reinterpret_cast<const unsigned char*>(site);
			int32_t displacement;
			memcpy(&displacement, p + 1, sizeof(displacement));
			return p[0] == 0xE8 && site + 5 + static_cast<int64_t>(displacement) == target;
		}

		void InstallIpPrivacyHooks()
		{
			if (!bo3::supported_build())
			{
				return;
			}
			const unsigned char senderBytes[] = { 0x40, 0x53, 0x55, 0x56, 0x57, 0xB8, 0xC8, 0x00, 0x02, 0x00 };
			const unsigned char serializerBytes[] = { 0x40, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00 };
			const unsigned char localBytes[] = { 0x48, 0x8B, 0xD1, 0x48, 0x85, 0xC9, 0x74, 0x1F };
			const unsigned char infoBytes[] = { 0x40, 0x53, 0x55, 0x56, 0x57, 0xB8, 0x98, 0x00, 0x02, 0x00 };
			if (memcmp((void*)REBASE(senderRva), senderBytes, sizeof(senderBytes)) ||
				memcmp((void*)REBASE(serializeRva), serializerBytes, sizeof(serializerBytes)) ||
				memcmp((void*)REBASE(localXuidRva), localBytes, sizeof(localBytes)) ||
				memcmp((void*)REBASE(infoSendRva), infoBytes, sizeof(infoBytes)) ||
				!MatchesIpPrivacyCall(REBASE(senderCallRva), REBASE(senderRva)) ||
				!MatchesIpPrivacyCall(REBASE(lobbyStateSerializeCallRva), REBASE(serializeRva)) ||
				!MatchesIpPrivacyCall(REBASE(inviteSerializeCallRva), REBASE(serializeRva)) ||
				!MatchesIpPrivacyCall(REBASE(infoSendCallRva), REBASE(infoSendRva)))
			{
				return;
			}
			if (MH_CreateHook((void*)REBASE(senderRva), hkLobbySendMemberInfo, (void**)&LobbySendMemberInfo) != MH_OK)
			{
				return;
			}
			if (MH_CreateHook((void*)REBASE(serializeRva), hkCommonAddrSerialize, (void**)&CommonAddrSerialize) != MH_OK)
			{
				MH_RemoveHook((void*)REBASE(senderRva));
				LobbySendMemberInfo = nullptr;
				return;
			}
			if (MH_CreateHook((void*)REBASE(infoSendRva), hkLobbySendInfoResponse, (void**)&LobbySendInfoResponse) != MH_OK)
			{
				MH_RemoveHook((void*)REBASE(serializeRva));
				MH_RemoveHook((void*)REBASE(senderRva));
				CommonAddrSerialize = nullptr;
				LobbySendMemberInfo = nullptr;
				return;
			}
		}
	}


	// From Scropts-QOL
	const std::vector<uintptr_t> isModLoadedAddrs =
	{
		{ 0x20EB3C4 },
		{ 0x20EB3E4 },
		{ 0x20EB324 },
		{ 0x20EB2F4 },
		{ 0x20EAD97 },
		{ 0x13E6A74 },
		{ 0x15E7EDB },
		{ 0x15E87DB },
		{ 0x15EBAE9 },
		{ 0x15F1F29 },
		{ 0x15F1FD9 },
		{ 0x15F20A0 },
		{ 0x15F7F60 },
		{ 0x1A80D1D },
		{ 0x1A9AD29 },
		{ 0x1E9432B },
		{ 0x1E9C8AE },
		{ 0x1EA5669 },
		{ 0x1EBF6CD },
		{ 0x20EAD5D },
	};

	uintptr_t GetCallsiteFromReturn(void* returnAddress)
	{
		uint8_t* ret = (uint8_t*)returnAddress;

		if (ret[-5] == 0xE8)
		{
			return (uintptr_t)(ret - 5);
		}

		for (int i = 1; i <= 16; i++)
		{
			if (ret[-i] == 0xE8)
			{
				return (uintptr_t)(ret - i);
			}
		}

		return (uintptr_t)returnAddress;
	}

	namespace functions
	{
		__int64 hkLiveInventory_GetItemQuantity(ControllerIndex_t controllerIndex, int itemId) {

			#if SPOOF_UNLOCK
				// Source: /gamedata/loot/zmlootitems.csv
				if (itemId >= 1000000010 && itemId < 1000000200) {
					return SPOOF_GUM_COUNT;
				} else {
					return 1;
				}
			#endif

			return LiveInventory_GetItemQuantity(controllerIndex, itemId);
		}

		bool hkLiveInventory_AreExtraSlotsPurchased(ControllerIndex_t controllerIndex) {
		
			#if SPOOF_UNLOCK
				return true;
			#endif

			return LiveInventory_AreExtraSlotsPurchased(controllerIndex);
		}

		const char* hkInfo_ValueForKey(char* a1, __int64 a2) {
			return Info_ValueForKey(a1, a2);
		}
		
		// Caused uninstalled content to show as available.
		bool hkLiveInventory_IsValid(ControllerIndex_t controllerIndex) {

			#if SPOOF_UNLOCK
				return true;
			#endif

			return LiveInventory_IsValid(controllerIndex);
		}

		// Source: /gamedata/store/common/incentives.csv
		bool hkLiveEntitlements_IsEntitlementActiveForController(ControllerIndex_t controllerIndex, int incentiveId) {

			#if SPOOF_UNLOCK

				// Invalid / Duplicates
				if (incentiveId == 29 || incentiveId == 30 || incentiveId == 34) {
					return false;
				}

				#if SPOOF_SKIP_CWL

					if (incentiveId == 21 || incentiveId == 22 || incentiveId == 23) {
						return false;
					}

				#endif

				return true;

			#endif

			return LiveEntitlements_IsEntitlementActiveForController(controllerIndex, incentiveId);
		}

		bool hkUserHasLicenseForApp(__int64 mapInfo, __int64* userObj) {
			#if SPOOF_UNLOCK
				if (userObj)
				{
					*((BYTE*)userObj + 13) = 1;
					*((BYTE*)userObj + 12) |= 0;
					*((DWORD*)userObj + 4) |= 8u;
				}
				return true;
			#endif

			return UserHasLicenseForApp(mapInfo, userObj);
		}

		const char* hkBG_Cache_GetScriptMenuNameForIndex(unsigned int inst, unsigned int index)
		{
			if (index >= 64u)
				return bad_str;

			return BG_Cache_GetScriptMenuNameForIndex(inst, index);
		}

		const char* hkBG_Cache_GetEventStringNameForIndex(unsigned int inst, unsigned int index)
		{
			if (index >= 256u)
				return bad_str;

			return BG_Cache_GetEventStringNameForIndex(inst, index);
		}

		const char* hkBG_Cache_GetLocStringNameForIndex(unsigned int inst, unsigned int index)
		{
			if (index >= 2048u)
				return bad_str;

			return BG_Cache_GetLocStringNameForIndex(inst, index);
		}

		const char* hkBG_Cache_GetLUIMenuForIndex(unsigned int inst, unsigned int index)
		{
			if (index >= 64u)
				return bad_str;

			return BG_Cache_GetLUIMenuForIndex(inst, index);
		}

		const char* __fastcall hkBG_Cache_GetLUIMenuDataForIndex(unsigned int inst, unsigned int index)
		{
			if (index >= 128u)
				return bad_str;

			return BG_Cache_GetLUIMenuDataForIndex(inst, index);
		}

		void hkLiveInvites_AcceptInvite(UINT controllerIndex, DWORD* message, __int64 recepientXUID) // Prevent non-friends from 'pulling' us into lobbies.
		{
			if (Protection::IsFriendsOnly)
			{
				if (!Protection::IsFriendByXUIDUncached(recepientXUID))
				{
					return;
				}
			}
			return LiveInvites_AcceptInvite(controllerIndex, message, recepientXUID);
		}

		void hkLiveInvites_JoinMessageAction(UINT controllerIndex, DWORD* message, __int64 recepientXUID) // Prevent non-friends from 'pulling' us into lobbies.
		{
			if (Protection::IsFriendsOnly)
			{
				if (!Protection::IsFriendByXUIDUncached(recepientXUID))
				{
					return;
				}
			}
			return LiveInvites_JoinMessageAction(controllerIndex, message, recepientXUID);
		}

		__int64 hkLiveInvites_SendJoinInfo(UINT controllerIndex, __int64 recepientXUID, __int64 a3) // Prevent non-friends from 'pulling' us into lobbies.
		{
			if (Protection::IsFriendsOnly)
			{
				if (!Protection::IsFriendByXUIDUncached(recepientXUID))
				{
					return 0;
				}
			}

			struct InviteRecipientScope
			{
				uint64_t previous = inviteRecipientXuid;
				~InviteRecipientScope() { inviteRecipientXuid = previous; }
			} recipientScope;
			inviteRecipientXuid = recepientXUID;

			return LiveInvites_SendJoinInfo(controllerIndex, recepientXUID, a3);

		}

		char hkUI_BrowserOpen(__int64 a1)
		{
			return 0;
		}

		bool hkLive_UserGetName(ControllerIndex_t controllerIndex, char* buf, int bufSize) {

			__int64 v3; // rbx
			int* v6; // rax
			int v9; // [rsp+40h] [rbp+8h] BYREF

			v3 = bufSize;
			v9 = bufSize;
			Memset(buf, 0i64, bufSize);
			v6 = &v9;

			Live_Base_UserGetName((UINT8*)buf, *v6, 1);

			return 1;
		}

		float hkflsomeWeirdCharacterIndex(__int64 a1, int a2, int a3) {

			__int64 v3; // r9

			v3 = *(DWORD64*)(a1 + 24i64 * a2 + 56);
			if (v3) {
				return flsomeWeirdCharacterIndex(a1, a2, a3);
			}

			return -1.0f;

		}

		bool hkCL_ConnectionlessCMD(int clientNum, netadr_t* from, msg_t* msg) {

			auto v7 = *(int**)(Sys_GetTLS() + 24);
			auto v8 = *v7;
			auto message = **(CHAR***)&v7[2 * v8 + 34];

			// From v2.04
			auto mode = Com_SessionMode_GetModeName();

			if ((!Protection::I_stricmp(message, "requeststats") || !Protection::I_stricmp(message, "requeststats\n")) && !Protection::I_stricmp(mode, "CP"))
			{
				return CL_ConnectionlessCMD(clientNum, from, msg);
			}

			// Filter packets, only allow legit packets through, block the rest
			if (is_in_array(message, legit_packets)) {
				return CL_ConnectionlessCMD(clientNum, from, msg);
			}

			return 1;
		}
		
		const char* __fastcall hkCL_GetConfigString(std::int32_t configStringIndex)
		{
			constexpr std::int32_t configStringOffsetCount = 7260;
			if (configStringIndex < 0 || configStringIndex >= configStringOffsetCount)
			{
				return "";
			}

			constexpr auto mspreload_command = "mspreload";
			std::vector<int> config_strings = { 3514, 3627 };

			auto mode = Com_SessionMode_GetModeName();
			if (mode && !Protection::I_stricmp(mode, "CP"))
			{
				return CL_GetConfigString(configStringIndex);
			}

			if (is_in_number_array(configStringIndex, config_strings))
			{
				if (auto config_string{ CL_GetConfigString(configStringIndex) }; is_equal(config_string, mspreload_command, std::strlen(mspreload_command), false))
				{
					// Loadside attempt caught, return empty string to prevent crash
					CL_StoreConfigString(configStringIndex, "");
				}
			}

			return CL_GetConfigString(configStringIndex);
		}

		void hkLobbyMsgRW_PrintMessage()
		{
			// do nothing, bugged function
		}

		__int32 hkLobbyMsgRW_PrintDebugMessage()
		{
			return 0;
		}

		void hkExecLuaCMD()
		{
			// do nothing, bugged function
		}

		const char* hkSEH_ReplaceDirectiveInStringWithBinding(int localClientNum, const char* translatedString, char* finalString)
		{
			char input[4096];

			if (!translatedString)
			{
				translatedString = "";
			}

			if (strlen(translatedString) > 4095)
			{
				return 0;
			}

			if (!finalString)
			{
				return 0;
			}

			strcpy_s(input, translatedString);
			input[4095] = 0;
			int max = strlen(input);

			for (int i = 0; i < max; i++)
			{
				if (input[i] != '^' || (i + 1) >= max)
				{
					continue;
				}
				if (input[i + 1] != 'B')
				{
					continue;
				}
				bool b_found = false;
				int j = i + 2;
				int count = 0;
				for (; j < max; j++, count++)
				{
					if (input[j] == '^')
					{
						b_found = true;
						if (count >= 0x40)
						{
							b_found = false;
						}
						break;
					}
				}
				if (!b_found)
				{
					input[i] = '.';
					i++;
				}
				else
				{
					i = j;
				}
			}

			auto tokenPos = strstr(input, "[{");
			while (tokenPos)
			{
				auto endTokenPos = strstr(tokenPos + 2, "}]");
				if (!endTokenPos || (endTokenPos - tokenPos) >= 0x100)
				{
					*tokenPos = '.';
					*(tokenPos + 1) = '.';
				}
				tokenPos = strstr(tokenPos + 2, "[{");
			}

			return SEH_ReplaceDirectiveInStringWithBinding(localClientNum, input, finalString);
		}

		__int64 hkqmemcpy(char* dest, char* source, __int32 size)
		{
			if (size < 0)
			{
				*dest = 0;
				*source = 0;
				return 0;
			}
			return qmemcpy(dest, source, size);
		}

		bool hkUI_DoModelStringReplacement(__int32 controllerIndex, char* element, const char* source, char* dest, unsigned int destSize)
		{
			char input[4096]{};
			strcpy_s(input, source);
			input[4095] = 0;
			int max = strlen(input);

			bool b_replace = false;
			for (int i = 0; i < max; i++)
			{
				if (input[i] != '$' || (i + 1) >= max)
				{
					continue;
				}
				if (input[i + 1] != '(')
				{
					continue;
				}
				bool b_found = false;
				int j = i + 2;
				for (; j < max; j++)
				{
					if (input[j] == ')')
					{
						b_found = true;
						break;
					}
				}
				if (!b_found)
				{
					b_replace = true;
					input[i] = '.';
					input[i + 1] = '.';
					i++;
				}
				else
				{
					i = j;
				}
			}

			if (b_replace)
			{
				strcpy_s(dest, destSize, input);
				*(dest + destSize - 1) = 0;
				return true;
			}

			return UI_DoModelStringReplacement(controllerIndex, element, input, dest, destSize);
		}

		const char* hkLobbyTypes_GetMsgTypeName(__int32 index)
		{
			if (index < -1)
			{
				return "invalid";
			}

			if (index > MESSAGE_TYPE_DEMO_STATE)
			{
				if (index >= MESSAGE_TYPE_ZBR_COUNT)
				{
					return "invalid";
				}

				return "invalid";
			}

			return LobbyTypes_GetMsgTypeName(index);
		}		
		
		__int64 hkSys_VerifyPacketChecksum(const char* payload, __int32 payloadLen)
		{
			if (payloadLen >= 2)
			{
				auto newLen = payloadLen - 2;
				auto checksum = (unsigned __int16)Protection::PrivatePassword[1] ^ Sys_Checksum((unsigned __int8*)payload, payloadLen - 2);
				if (*(unsigned __int16*)(newLen + payload) == (unsigned __int16)checksum)
				{
					return newLen;
				}
				else
				{
					// check if the last time we updated the private password was within the past second
					if (GetTickCount64() <= Protection::PrivatePassword[2] + 1500)
					{
						checksum = checksum ^ (unsigned __int16)Protection::PrivatePassword[1] ^ (unsigned __int16)Protection::PrivatePassword[0];
						if (*(unsigned __int16*)(newLen + payload) == (unsigned __int16)checksum)
						{
							return newLen;
						}
					}
				}
			}
			return -1;
		}

		unsigned __int16 hkSys_ChecksumCopy(const char* desta, const char* srca, __int32 length) {
			auto val = Sys_ChecksumCopy(desta, srca, length);
			/*if ((*(__int32*)(LOCAL_CLIENT_CONSTATE + 8) >= 0xB))
			{
				val ^= (__int16)Protection::PrivatePassword[1];
			}*/
			val ^= (unsigned __int16)Protection::PrivatePassword[1];
			return val;
		}

		void __report_gsfailure_hook(__int64 security_cookie) { *(__int64*)(0x17) = 0; };

		const char* hkCOD_GetBuildTitle()
		{
			return zbr_window_text;
		}

		void hkLiveSteam_InitServer() 
		{
			return;
		}

		bool hkLive_SystemInfo(int controllerIndex, int infoType, char* outputString, const int outputLen)
		{
			if (infoType)
			{
				return Live_SystemInfo(controllerIndex, infoType, outputString, outputLen);
			}
			strcpy_s(outputString, outputLen, ZBR_VERSION_FULL);
			return true;
		}

		bool Global_InstantMessage(uintptr_t thisptr, unsigned __int64 sender_id, const char* sender_name, uintptr_t msg, unsigned int size)
		{
			return false; // Block all instant messages from this source
		}

		uintptr_t localInstantDispatchReturnAddress = 0;
		bool hkdwInstantDispatchMessage(__int64 senderXuid, unsigned int controllerIndex, const char* message, unsigned int messageSize)
		{
			if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == localInstantDispatchReturnAddress)
			{
				return dwInstantDispatchMessage(senderXuid, controllerIndex, message, messageSize);
			}

			constexpr unsigned int headerSize = 2;
			char data[2048]{};
			if (!message || controllerIndex > CONTROLLER_INDEX_2 ||
				messageSize <= headerSize || messageSize >= sizeof(data) + headerSize)
			{
				return false;
			}

			msg_t msg{};
			MSG_InitReadOnly(&msg, message, messageSize);
			MSG_BeginReading(&msg);
			if (MSG_ReadByte(&msg) != '1' || msg.overflowed)
			{
				return false;
			}

			const auto packetType = MSG_ReadByte(&msg);
			if (msg.overflowed || msg.readcount >= msg.cursize || packetType == 0x65 || packetType == 0x6D)
			{		
				return false;
			}

			const auto size = msg.cursize - msg.readcount;
			if (size >= sizeof(data))
			{
				return false;
			}

			MSG_ReadData(&msg, data, size);
			if (msg.overflowed)
			{
				return false;
			}

			if (packetType == 0x66)
			{
				if (size != 0x64)
				{
					return false;
				}
				uint32_t joinType;
				memcpy(&joinType, data, sizeof(joinType));
				if (!joinType)
				{
					return false;
				}
			}

			if (Protection::ShouldDropLobbyInstantMessage(senderXuid, data, size))
			{
				return false;
			}
			if (packetType == 'h')
			{
				return dwInstantDispatchMessage(senderXuid, controllerIndex, message, messageSize);
			}
			return LobbyMsg_HandleIM(controllerIndex, senderXuid, data, size);
		}

		__int64 __fastcall hkLivePresence_Serialize(__int64 a1, __int64 a2)
		{
			if (!a1 || !a2)
				return 0;

			int* packedPtr = *reinterpret_cast<int**>(a1 + 16);

			if (!packedPtr)
				return 0;

			int packed = *packedPtr;
			int count = (packed >> 2) & 0x1F;

			constexpr int maxPlayers = 18;

			if (count > maxPlayers)
			{
				int sanitized = packed;

				sanitized &= ~(0x1F << 2);
				sanitized |= (maxPlayers & 0x1F) << 2;

				*packedPtr = sanitized;
			}

			return LivePresence_Serialize(a1, a2);
		}

		using tLivePresenceSerializeData = int(__fastcall*)(bool reading, void* presence, unsigned char* buffer, size_t capacity);
		tLivePresenceSerializeData LivePresenceSerializeData = nullptr;

		int __fastcall hkLivePresenceSerializeData(bool reading, void* presence, unsigned char* buffer, size_t capacity)
		{
			const int written = LivePresenceSerializeData(reading, presence, buffer, capacity);
			constexpr size_t startupTimestampOffset = 20;
			constexpr size_t startupTimestampEnd = startupTimestampOffset + sizeof(uint32_t);
			if (!reading && Protection::IsFriendsOnly && buffer &&
				written >= static_cast<int>(startupTimestampEnd) && capacity >= startupTimestampEnd &&
				(buffer[0] == 1 || buffer[0] == 2))
			{
				memset(buffer + startupTimestampOffset, 0, sizeof(uint32_t));
			}
			return written;
		}

		void InstallPresencePrivacyHook()
		{
			if (!bo3::supported_build()) return;
			const unsigned char prologue[] = { 0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18,
				0x48, 0x89, 0x54, 0x24, 0x10, 0x88, 0x4C, 0x24, 0x08 };
			const auto serializer = reinterpret_cast<void*>(REBASE(0x1E87920));
			if (memcmp(serializer, prologue, sizeof(prologue)))
			{
				return;
			}
			MH_CreateHook(serializer, hkLivePresenceSerializeData,
				reinterpret_cast<void**>(&LivePresenceSerializeData));
		}

		bool hkLobbyMsgRW_PrepWriteMsg(__int64 lobbyMsg, __int64 data, int length, int msgType)
		{
			if (LobbyMsgRW_PrepWriteMsg(lobbyMsg, data, length, msgType))
			{
				const auto passwordPrefix = static_cast<unsigned short>(Protection::PrivatePassword[1] >> 16);
				const auto firstByte = static_cast<unsigned char>(passwordPrefix);
				if (firstByte)
				{
					((void(__fastcall*)(__int64, unsigned char))PTR_MSG_WriteByte)(lobbyMsg, firstByte);
					((void(__fastcall*)(__int64, unsigned char))PTR_MSG_WriteByte)(lobbyMsg, static_cast<unsigned char>(passwordPrefix >> 8));
					if (reinterpret_cast<const LobbyMsg*>(lobbyMsg)->msg.overflowed)
					{
						return false;
					}
				}
				return true;
			}
			return false;
		}

		bool hkLobbyMsgRW_PrepReadMsg(__int64 lm)
		{
			if (!LobbyMsgRW_PrepReadMsg(lm))
			{
				return false;
			}

			const auto* lobby = reinterpret_cast<const LobbyMsg*>(lm);
			const auto passwordPrefix = static_cast<unsigned short>(Protection::PrivatePassword[1] >> 16);
			const auto firstByte = static_cast<unsigned char>(passwordPrefix);
			if (!firstByte)
			{
				return true;
			}

			const auto prefix1 = ((unsigned char(__fastcall*)(__int64))PTR_MSG_ReadByte)(lm);
			const auto prefix2 = ((unsigned char(__fastcall*)(__int64))PTR_MSG_ReadByte)(lm);
			return !lobby->msg.overflowed && prefix1 == firstByte && prefix2 == static_cast<unsigned char>(passwordPrefix >> 8);
		}

		bool hkLobbyMsgRW_PackageInt(LobbyMsg* lobbyMsg, const char* key, __int32* val)
		{
			
			bool result = LobbyMsgRW_PackageInt(lobbyMsg, key, val);

			if (result && (!Protection::I_stricmp(key, "lobbytype") || !Protection::I_stricmp(key, "srclobbytype") || !Protection::I_stricmp(key, "destlobbytype")))
			{

				if (*val < LOBBY_TYPE_FIRST || *val > LOBBY_TYPE_LAST)
				{
					return false;
				}
			}
			return result;
		}

		bool hkLobbyMsgRW_PackageUInt(LobbyMsg* lobbyMsg, const char* key, unsigned __int32* val)
		{
			bool result = LobbyMsgRW_PackageUInt(lobbyMsg, key, val);
			if (result && (!Protection::I_stricmp(key, "lobbytype") || !Protection::I_stricmp(key, "srclobbytype") || !Protection::I_stricmp(key, "destlobbytype")))
			{
				if (*val > static_cast<unsigned __int32>(LOBBY_TYPE_LAST))
				{
					return false;
				}
			}
			if (result && (!Protection::I_stricmp(key, "datamask")))
			{
				if (*val == 0)
				{
					return false;
				}
				__int32 state = *(__int32*)REBASE(0x1686E874);
				state = state << 28 >> 28;
				if (state)
				{
					return result;
				}
				return !(*val & 512);
			}
			return result;
		}

		bool hkLobbyMsgRW_PackageUChar(LobbyMsg* lobbyMsg, const char* key, unsigned char* val)
		{
			bool result = LobbyMsgRW_PackageUChar(lobbyMsg, key, val);
			if (result && !Protection::I_stricmp(key, "nattype"))
			{
				if (*val > 4) // 4 is "unknown" which is the highest valid nat type
				{
					*val = 4;
				}
			}
			return result;
		}

		void hkCMD_MenuReponse_f(char* ent)
		{
			char mres[1024]{};
			char szMenuName[1024]{};

			// cant call original cause arxan pointer decryption routines, but its fine we can just recreate and omit some other useless stuff while we are at it.
			int nesting = *(__int32*)REBASE(0x1681BEB0);
			int num_args = ((__int32*)REBASE(0x1681BF14))[nesting];
			int menuIndex = 0;

			if (num_args != 4)
			{
				strcpy_s(mres, "bad");
			}
			else
			{
				SV_Cmd_ArgvBuffer(1, szMenuName, 1024);

				auto svId = atoi(szMenuName);

				if (svId != *(__int32*)REBASE(0x17679580))
				{
					return; // unamused
				}

				SV_Cmd_ArgvBuffer(2, szMenuName, 1024);

				menuIndex = atoi(szMenuName);

				if ((unsigned __int32)menuIndex > 0x3Fu)
				{
					szMenuName[0] = 0;
				}
				else
				{
					strcpy_s(szMenuName, BG_Cache_GetScriptMenuNameForIndex(0, menuIndex));
				}

				SV_Cmd_ArgvBuffer(3, mres, 1024);
			}

			if (!Protection::I_stricmp(mres, "badspawn"))
			{
				return;
			}

			auto mode = Com_SessionMode_GetModeName();

			bool isCampaign = mode && !Protection::I_stricmp(mode, "CP");

			if (*(__int32*)ent) // not host
			{
				bool killServer = !Protection::I_stricmp(mres, "killserverpc");
				bool endGame = !Protection::I_stricmp(mres, "endgame");
				bool endRound = !Protection::I_stricmp(mres, "endround");
				bool restartLevelZM = !Protection::I_stricmp(mres, "restart_level_zm");

				if (killServer || restartLevelZM ||	(!isCampaign && (endGame || endRound)))
				{
					// someone who is not host tried to end the game
					snprintf(mres, 1024, "tempBanClient %i\n", *(__int32*)ent);
					Protection::Cbuf_AddText(0, mres, 0);
					return;
				}
			}

			bool killServer = !Protection::I_stricmp(mres, "killserverpc");
			bool endGame = !Protection::I_stricmp(mres, "endgame");
			bool endRound =	!Protection::I_stricmp(mres, "endround");
			bool campaignTransition = isCampaign && (endGame || endRound);

			if ((!killServer && !endGame && !endRound) || campaignTransition ||	LobbyHost_IsHost(1u))
			{
				Scr_AddString(0, mres);
				Scr_AddString(0, szMenuName);
				__int32 thread = Scr_ExecEntThread(ent, (void*)*(__int64*)REBASE(0xA5A6810), 2);
				Scr_FreeThread(0, thread);
			}
			else
			{
				// someone who is not host tried to end the game
				snprintf(mres, 1024, "tempBanClient %i\n", *(__int32*)ent);
				Protection::Cbuf_AddText(0, mres, 0);
				return;
			}
		}

		void hk_CMD_MenuResponseCached_f(char* ent)
		{
			char mres[1024]{};
			char szMenuName[1024]{};

			// cant call original cause arxan pointer decryption routines, but its fine we can just recreate and omit some other useless stuff while we are at it.
			int nesting = *(__int32*)REBASE(0x1681BEB0);
			int num_args = ((__int32*)REBASE(0x1681BF14))[nesting];
			int menuIndex = 0;

			if (num_args != 4)
			{
				strcpy_s(mres, "bad");
			}
			else
			{
				SV_Cmd_ArgvBuffer(1, szMenuName, 1024);
				auto svId = atoi(szMenuName);
				if (svId != *(__int32*)REBASE(0x17679580))
				{
					return; // unamused
				}
				SV_Cmd_ArgvBuffer(2, szMenuName, 1024);
				menuIndex = atoi(szMenuName);
				if ((unsigned __int32)menuIndex > 0x3Fu)
				{
					szMenuName[0] = 0;
				}
				else
				{
					strcpy_s(szMenuName, BG_Cache_GetScriptMenuNameForIndex(0, menuIndex));
				}
				SV_Cmd_ArgvBuffer(3, mres, 1024);
				auto eventIndex = (unsigned int)atoi(mres);
				strcpy_s(mres, BG_Cache_GetEventStringNameForIndex(0, eventIndex));
			}

			if (!Protection::I_stricmp(mres, "badspawn"))
			{
				return;
			}

			auto mode = Com_SessionMode_GetModeName();
			bool isCampaign = mode && !Protection::I_stricmp(mode, "CP");

			if (*(__int32*)ent) // not host
			{
				bool killServer = !Protection::I_stricmp(mres, "killserverpc");
				bool endGame = !Protection::I_stricmp(mres, "endgame");
				bool endRound = !Protection::I_stricmp(mres, "endround");
				bool restartLevelZM = !Protection::I_stricmp(mres, "restart_level_zm");

				if (killServer || restartLevelZM || (!isCampaign && (endGame || endRound)))
				{
					snprintf(mres, 1024, "tempBanClient %i\n", *(__int32*)ent);
					Protection::Cbuf_AddText(0, mres, 0);
					return;
				}
			}

			bool killServer = !Protection::I_stricmp(mres, "killserverpc");
			bool endGame = !Protection::I_stricmp(mres, "endgame");
			bool endRound = !Protection::I_stricmp(mres, "endround");

			bool campaignTransition =isCampaign && (endGame || endRound);

			if ((!killServer && !endGame && !endRound) || campaignTransition ||	LobbyHost_IsHost(1u))
			{
				Scr_AddString(0, mres);
				Scr_AddString(0, szMenuName);

				__int32 thread = Scr_ExecEntThread(ent, (void*)*(__int64*)REBASE(0xA5A6810), 2);

				Scr_FreeThread(0, thread);
			}
			else
			{
				snprintf(mres, 1024, "tempBanClient %i\n", *(__int32*)ent);

				Protection::Cbuf_AddText(0, mres, 0);
				return;
			}
		}

		__int32 hkUI_Model_GetModelFromPath_0(__int64 parentNodeIndex, const char* path)
		{
			if (!path)
			{
				return 0;
			}
			int len = strlen(path);
			int keySize = 0;
			for (int i = 0; i < len; i++)
			{
				if (path[i] != '.')
				{
					keySize++;
				}
				else
				{
					if (keySize >= 64)
					{
						return 0;
					}
					keySize = 0;
				}
			}
			if (keySize >= 64)
			{
				return 0;
			}
			return UI_Model_GetModelFromPath_0(parentNodeIndex, path);
		}

		__int32 hkUI_Model_GetModelFromPath(__int64 parentNodeIndex, const char* path)
		{
			if (!path)
			{
				return 0;
			}
			int len = strlen(path);
			int keySize = 0;
			for (int i = 0; i < len; i++)
			{
				if (path[i] != '.')
				{
					keySize++;
				}
				else
				{
					if (keySize >= 64)
					{
						return 0;
					}
					keySize = 0;
				}
			}
			if (keySize >= 64)
			{
				return 0;
			}
			return UI_Model_GetModelFromPath(parentNodeIndex, path);
		}

		__int32 hkUI_Model_CreateModelFromPath(__int64 parentNodeIndex, const char* path)
		{
			if (!path)
			{
				return 0;
			}
			int len = strlen(path);
			int keySize = 0;
			for (int i = 0; i < len; i++)
			{
				if (path[i] != '.')
				{
					keySize++;
				}
				else
				{
					if (keySize >= 64)
					{
						return 0;
					}
					keySize = 0;
				}
			}
			if (keySize >= 64)
			{
				return 0;
			}
			return UI_Model_CreateModelFromPath(parentNodeIndex, path);
		}

		__int32 hkUI_Model_AllocateNode(__int32 ancestorIndex, const char* path, bool persistent)
		{
			if (!path)
			{
				return 0;
			}
			if (!*(__int16*)REBASE(0x16293150)) // out of model paths to use (TODO: should we instead back this off and restart the UI?)
			{
				return 0;
			}
			if (strlen(path) >= 64)
			{
				return 0;
			}
			return UI_Model_AllocateNode(ancestorIndex, path, persistent);
		}

		// From Scropts-QOL
		bool hkMods_IsModsLoaded()
		{

			#if SPOOF_RANKED

				void* ret = _ReturnAddress();
				uintptr_t callsite = GetCallsiteFromReturn(ret);
				uintptr_t relativeCall = bo3::february_rva(callsite);

				for (auto addr : isModLoadedAddrs)
				{
					if (relativeCall == addr)
					{
						return false;
					}
				}

			#endif

			return Mods_IsModsLoaded();
		}

		bool hkMods_IsModsLoaded_1() 
		{
			#if SPOOF_RANKED
				return false;
			#endif

			return Mods_IsModsLoaded_1();
		}

		bool hkMods_SubscribeUGC(__int64 a1)
		{
			if (!Protection::IsAutoInstallModsEnabled)
			{
				return false;
			}

			return Mods_SubscribeUGC(a1);
		}

	}

	void ApplyVMTHooks()
	{

		auto ptr = *(uintptr_t*)DW_LOBBY;
		auto vmt = **(uintptr_t***)(ptr + 1384);

		auto vtable_buf = new uintptr_t[50];
		for (auto count = 0; count < 50; ++count) {
			vtable_buf[count] = vmt[count];
		}

		**(uintptr_t**)(ptr + 1384) = (uintptr_t)vtable_buf;
		*(uintptr_t*)(**(uintptr_t**)(ptr + 1384) + 192) = (uintptr_t)functions::Global_InstantMessage;

	}

	void ApplyMemoryPatches()
	{
		auto OldProtection = 0ul;
		// SL fix (nop out the calls to com_error)
		VirtualProtect((__int32*)REBASE(0x1964766), 5, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(__int32*)REBASE(0x1964766) = 0x90909090;
		*(char*)(REBASE(0x1964766) + 4) = 0x90;
		VirtualProtect((__int32*)REBASE(0x1964766), 5, OldProtection, &OldProtection);

		// SL fix (nop out the calls to com_error)
		VirtualProtect((__int32*)REBASE(0x19646A7), 5, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(__int32*)REBASE(0x19646A7) = 0x90909090;
		*(char*)(REBASE(0x19646A7) + 4) = 0x90;
		VirtualProtect((__int32*)REBASE(0x19646A7), 5, OldProtection, &OldProtection);

		VirtualProtect((__int32*)REBASE(0x1EEACF2), 4, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(char*)REBASE(0x1EEACF2 + 1) = 0xB7; // fix movsx issue with package readglob
		VirtualProtect((__int32*)REBASE(0x1EEACF2), 4, OldProtection, &OldProtection);

		VirtualProtect((__int32*)PTR_Cmp_TokenizeStringInternal, 1, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(char*)PTR_Cmp_TokenizeStringInternal = 0x2F;
		VirtualProtect((__int32*)PTR_Cmp_TokenizeStringInternal, 1, OldProtection, &OldProtection);

		// process priority
		VirtualProtect((__int32*)REBASE(0x22BC1CD), 4, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(__int32*)REBASE(0x22BC1CD) = 0x00008000; // above normal
		VirtualProtect((__int32*)REBASE(0x22BC1CD), 4, OldProtection, &OldProtection);

		VirtualProtect((__int32*)REBASE(0x22BC1D2), 4, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(__int32*)REBASE(0x22BC1D2) = 0x00008000; // above normal
		VirtualProtect((__int32*)REBASE(0x22BC1D2), 4, OldProtection, &OldProtection);

		// movsx -> movzx
		VirtualProtect((__int32*)REBASE(0x1F21EF8), 1, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(char*)REBASE(0x1F21EF8) = 0xb6;
		VirtualProtect((__int32*)REBASE(0x1F21EF8), 1, OldProtection, &OldProtection);

		// movsx -> movzx
		VirtualProtect((__int32*)REBASE(0x1CA4C84), 1, PAGE_EXECUTE_READWRITE, &OldProtection);
		*(char*)REBASE(0x1CA4C84) = 0xb6;
		VirtualProtect((__int32*)REBASE(0x1CA4C84), 1, OldProtection, &OldProtection);
	}

	void ApplyHooks()
	{
		functions::InstallIpPrivacyHooks();
		functions::InstallPresencePrivacyHook();
		campaign_fixes::InstallHooks();
		lua_symbols::InstallHooks();
		MH_CreateHook((LPVOID)REBASE(0x1EEA560), functions::hkLobbyMsgRW_PrepWriteMsg, (LPVOID*)&LobbyMsgRW_PrepWriteMsg);
		MH_CreateHook((LPVOID)REBASE(0x1EEB8D0), functions::hkLobbyMsgRW_PrepReadMsg, (LPVOID*)&LobbyMsgRW_PrepReadMsg);
		MH_CreateHook((LPVOID)REBASE(0x20E31C0), functions::hkCOD_GetBuildTitle, (LPVOID*)&COD_GetBuildTitle);
		MH_CreateHook((LPVOID)REBASE(0x1E016C0), functions::hkLive_SystemInfo, (LPVOID*)&Live_SystemInfo);
		MH_CreateHook((LPVOID)REBASE(0x1EDFA60), functions::hkLobbyTypes_GetMsgTypeName, (LPVOID*)&LobbyTypes_GetMsgTypeName);
		MH_CreateHook((LPVOID)REBASE(0x2BC4EB0), functions::hkqmemcpy, (LPVOID*)&qmemcpy);
		MH_CreateHook((LPVOID)REBASE(0x22C9650), functions::hkflsomeWeirdCharacterIndex, (LPVOID*)&flsomeWeirdCharacterIndex);
		MH_CreateHook((LPVOID)REBASE(0x221CE90), functions::hkSEH_ReplaceDirectiveInStringWithBinding, (LPVOID*)&SEH_ReplaceDirectiveInStringWithBinding);
		MH_CreateHook((LPVOID)REBASE(0x1EEA3E0), functions::hkLobbyMsgRW_PackageInt, (LPVOID*)&LobbyMsgRW_PackageInt);
		MH_CreateHook((LPVOID)REBASE(0x1EEA490), functions::hkLobbyMsgRW_PackageUInt, (LPVOID*)&LobbyMsgRW_PackageUInt);
		MH_CreateHook((LPVOID)REBASE(0x1EEA450), functions::hkLobbyMsgRW_PackageUChar, (LPVOID*)&LobbyMsgRW_PackageUChar);
		MH_CreateHook((LPVOID)REBASE(0x1F27400), functions::hkUI_DoModelStringReplacement, (LPVOID*)&UI_DoModelStringReplacement);
		MH_CreateHook((LPVOID)REBASE(0x1EA9C80), functions::hkLiveSteam_InitServer, (LPVOID*)&LiveSteam_InitServer);
		MH_CreateHook((LPVOID)REBASE(0x195F100), functions::hkCMD_MenuReponse_f, (LPVOID*)&CMD_MenuResponse_f);
		MH_CreateHook((LPVOID)REBASE(0x195EFA0), functions::hk_CMD_MenuResponseCached_f, (LPVOID*)&CMD_MenuResponseCached_f);
		MH_CreateHook((LPVOID)REBASE(0x200CF00), functions::hkUI_Model_GetModelFromPath_0, (LPVOID*)&UI_Model_GetModelFromPath_0);
		MH_CreateHook((LPVOID)REBASE(0x200D5B0), functions::hkUI_Model_GetModelFromPath, (LPVOID*)&UI_Model_GetModelFromPath);
		MH_CreateHook((LPVOID)REBASE(0x200CFC0), functions::hkUI_Model_CreateModelFromPath, (LPVOID*)&UI_Model_CreateModelFromPath);
		MH_CreateHook((LPVOID)REBASE(0x200CD00), functions::hkUI_Model_AllocateNode, (LPVOID*)&UI_Model_AllocateNode);
		MH_CreateHook((LPVOID)REBASE(0x211F5A0), functions::hkSys_VerifyPacketChecksum, (LPVOID*)&Sys_VerifyPacketChecksum);
		MH_CreateHook((LPVOID)REBASE(0x211F500), functions::hkSys_ChecksumCopy, (LPVOID*)&Sys_ChecksumCopy);
		MH_CreateHook((LPVOID)REBASE(0x1EEA940), functions::hkLobbyMsgRW_PrintMessage, (LPVOID*)&LobbyMsgRW_PrintMessage);
		MH_CreateHook((LPVOID)REBASE(0x1EEA680), functions::hkLobbyMsgRW_PrintDebugMessage, (LPVOID*)&LobbyMsgRW_PrintDebugMessage);
		MH_CreateHook((LPVOID)REBASE(0x1EF8A60), functions::hkExecLuaCMD, (LPVOID*)&ExecLuaCMD);
		MH_CreateHook((LPVOID)REBASE(0x1EBB200), functions::hkLive_UserGetName, (LPVOID*)&Live_UserGetName);
		MH_CreateHook((LPVOID)&__report_gsfailure, functions::__report_gsfailure_hook, (LPVOID*)&pOriginalGSFailure);
		const auto localDispatchCall = PTR_dwInstantSendMessage + 0x103;
		if (MH_CreateHook((LPVOID)PTR_dwInstantDispatchMessage, functions::hkdwInstantDispatchMessage, (LPVOID*)&dwInstantDispatchMessage) == MH_OK &&
			bo3::supported_build() && functions::MatchesIpPrivacyCall(localDispatchCall, PTR_dwInstantDispatchMessage))
		{
			functions::localInstantDispatchReturnAddress = localDispatchCall + 5;
		}
		MH_CreateHook((LPVOID)REBASE(0x134CD70), functions::hkCL_ConnectionlessCMD, (LPVOID*)&CL_ConnectionlessCMD);
		MH_CreateHook((LPVOID)REBASE(0x1E85450), functions::hkLivePresence_Serialize, (LPVOID*)&LivePresence_Serialize);
		MH_CreateHook((LPVOID)REBASE(0x1321130), functions::hkCL_GetConfigString, (LPVOID*)&CL_GetConfigString);
		MH_CreateHook((LPVOID)REBASE(0x20CB0C0), functions::hkMods_SubscribeUGC, (LPVOID*)&Mods_SubscribeUGC);
		MH_CreateHook((LPVOID)REBASE(0x1E19B30), functions::hkLiveInvites_AcceptInvite, (LPVOID*)&LiveInvites_AcceptInvite);
		MH_CreateHook((LPVOID)REBASE(0x1E724A0), functions::hkLiveInvites_SendJoinInfo, (LPVOID*)&LiveInvites_SendJoinInfo);
		MH_CreateHook((LPVOID)REBASE(0x1E72040), functions::hkLiveInvites_JoinMessageAction, (LPVOID*)&LiveInvites_JoinMessageAction);
		MH_CreateHook((LPVOID)REBASE(0x1EA4E30), functions::hkUI_BrowserOpen, (LPVOID*)&UI_BrowserOpen);
		/*MH_CreateHook((LPVOID)REBASE(0xA7DE0), functions::hkBG_Cache_GetScriptMenuNameForIndex, (LPVOID*)&BG_Cache_GetScriptMenuNameForIndex);
		MH_CreateHook((LPVOID)REBASE(0xA78A0), functions::hkBG_Cache_GetEventStringNameForIndex, (LPVOID*)&BG_Cache_GetEventStringNameForIndex);
		MH_CreateHook((LPVOID)REBASE(0xA7AB0), functions::hkBG_Cache_GetLocStringNameForIndex, (LPVOID*)&BG_Cache_GetLocStringNameForIndex);
		MH_CreateHook((LPVOID)REBASE(0xA7A00), functions::hkBG_Cache_GetLUIMenuForIndex, (LPVOID*)&BG_Cache_GetLUIMenuForIndex);
		MH_CreateHook((LPVOID)REBASE(0xA7990), functions::hkBG_Cache_GetLUIMenuDataForIndex, (LPVOID*)&BG_Cache_GetLUIMenuDataForIndex);*/
		MH_CreateHook((LPVOID)REBASE(0x1EAAD60), functions::hkUserHasLicenseForApp, (LPVOID*)&UserHasLicenseForApp);
		MH_CreateHook((LPVOID)REBASE(0x1DFCC60), functions::hkLiveInventory_GetItemQuantity, (LPVOID*)&LiveInventory_GetItemQuantity);
		MH_CreateHook((LPVOID)REBASE(0x1E06110), functions::hkLiveEntitlements_IsEntitlementActiveForController, (LPVOID*)&LiveEntitlements_IsEntitlementActiveForController);
		MH_CreateHook((LPVOID)REBASE(0x1DFC580), functions::hkLiveInventory_AreExtraSlotsPurchased, (LPVOID*)&LiveInventory_AreExtraSlotsPurchased);
		MH_CreateHook((LPVOID)REBASE(0x1DFDFE0), functions::hkLiveInventory_IsValid, (LPVOID*)&LiveInventory_IsValid);
		MH_CreateHook((LPVOID)REBASE(0x227BDA0), functions::hkInfo_ValueForKey, (LPVOID*)&Info_ValueForKey);
		MH_CreateHook((LPVOID)REBASE(0x20C8F60), functions::hkMods_IsModsLoaded, (LPVOID*)&Mods_IsModsLoaded);
		MH_CreateHook((LPVOID)REBASE(0x20C9AE0), functions::hkMods_IsModsLoaded_1, (LPVOID*)&Mods_IsModsLoaded_1);

		MH_EnableHook(MH_ALL_HOOKS);
	}

	void DestroyHooks()
	{
		MH_DisableHook(MH_ALL_HOOKS);
	}

}
