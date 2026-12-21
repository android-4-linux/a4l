// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; ModemManager's D-Bus API reference (Modem.Voice,
// Call) and the freedesktop Desktop Notifications spec. No GPL-3.0 sources.
//
// A call that an app makes is kept by a process of its own, `a4l call-keeper`:
// it shows a notification with a button to hang up, makes the call, and ends it
// when the user presses the button or the app's process is gone, however that
// went. So a call is never left going on, and costing money, by an app that
// crashed, and the user does not need the app to end it.
#ifndef ACL_SVC_MODEM_CALL_KEEPER_H
#define ACL_SVC_MODEM_CALL_KEEPER_H

#include <string>

namespace acl::modem {

// The process's main: reads the number and the app's label, a line each, from
// stdin, which the app's process then keeps open for as long as the call may go
// on. Returns the exit status, 0 for a call that was made.
int run_call_keeper();

// Starts one for the app's call. False where one runs already or it cannot be
// started. The number goes by a pipe, so no other user sees it. With "answer"
// for the number it answers the call that rings, and keeps that one.
bool start_call(const std::string& number, const std::string& label);

// Has it hang up. False where there is none.
bool end_call();

}  // namespace acl::modem

#endif  // ACL_SVC_MODEM_CALL_KEEPER_H
