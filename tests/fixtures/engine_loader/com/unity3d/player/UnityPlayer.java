// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (FrameLayout). No GPL-3.0 sources.
//
// A view under the name a Unity player's view has, and nothing more: a4l tells a Unity
// player's plain SurfaceView from a video one by the view it sits in.
package com.unity3d.player;

import android.content.Context;
import android.widget.FrameLayout;

public class UnityPlayer extends FrameLayout {
    public UnityPlayer(Context c) {
        super(c);
    }
}
