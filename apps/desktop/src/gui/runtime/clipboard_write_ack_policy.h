#ifndef CROSSDESK_CLIPBOARD_WRITE_ACK_POLICY_H_
#define CROSSDESK_CLIPBOARD_WRITE_ACK_POLICY_H_

namespace crossdesk {

inline bool ResolveClipboardWriteAckCapability(bool user_session_features_available,
                                                bool local_clipboard_sync_enabled,
                                                bool unattended_host,
                                                bool forwarded_capability) {
  if (!user_session_features_available) return false;
  return unattended_host ? forwarded_capability : local_clipboard_sync_enabled;
}

}  // namespace crossdesk

#endif  // CROSSDESK_CLIPBOARD_WRITE_ACK_POLICY_H_
