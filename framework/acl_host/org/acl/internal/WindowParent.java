// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.view.ViewParent as the Android SDK documents it, and
// the answers android.view.ViewRootImpl gives a window's views (AOSP, Apache-2.0). No GPL-3.0
// sources.
package org.acl.internal;

import android.graphics.Point;
import android.graphics.Rect;
import android.os.Bundle;
import android.view.ActionMode;
import android.view.ContextMenu;
import android.view.View;
import android.view.ViewParent;
import android.view.accessibility.AccessibilityEvent;

/**
 * The parent of the top view of a window a4l attaches itself (an Activity's decor), where
 * Android has the window's ViewRootImpl. Like it, it is not a View, and that is most of what
 * it is for: View.isShown() walks up the parents and says a view is shown only when it comes
 * to one that is not a View. A decor with no parent left every view in the window "not
 * shown", and dispatchAttachedToWindow told none of them it was visible
 * (onVisibilityAggregated). Spotify's watch feed starts a video only for a view that is
 * shown, and its video page stayed on its loading placeholder.
 *
 * a4l measures and lays out the window itself every frame, so a layout a view asks for needs
 * nothing done here. A redraw it asks for is passed on: a4l skips the frames in which nothing
 * changed, and a view's new content is only recorded when the frame is drawn. What a view asks
 * it, it answers as ViewRootImpl does: the window's bounds, and the default directions.
 */
final class WindowParent implements ViewParent {
    private final View mDecor;

    WindowParent(View decor) {
        mDecor = decor;
    }

    @Override public void requestLayout() {}

    @Override public boolean isLayoutRequested() {
        return false;
    }

    @Override public void requestTransparentRegion(View child) {}

    @Override public void invalidateChild(View child, Rect r) {
        PresentDriver.viewInvalidated();
    }

    @Override public ViewParent invalidateChildInParent(int[] location, Rect r) {
        PresentDriver.viewInvalidated();
        return null;
    }

    // Where a view's invalidate() ends up when the window draws with display lists.
    @Override public void onDescendantInvalidated(View child, View target) {
        PresentDriver.viewInvalidated();
    }

    @Override public ViewParent getParent() {
        return null;
    }

    @Override public void requestChildFocus(View child, View focused) {}

    // A view's keepScreenOn or system UI flags changed. Read when the main thread is idle.
    @Override public void recomputeViewAttributes(View child) {
        HostBootstrap.viewAttributesChanged(child);
    }

    @Override public void clearChildFocus(View child) {}

    // The window is the decor's size.
    @Override public boolean getChildVisibleRect(View child, Rect r, Point offset) {
        return r.intersect(0, 0, mDecor.getWidth(), mDecor.getHeight());
    }

    // As with no parent: a4l moves focus itself.
    @Override public View focusSearch(View v, int direction) {
        return null;
    }

    @Override public View keyboardNavigationClusterSearch(View currentCluster, int direction) {
        return null;
    }

    @Override public void bringChildToFront(View child) {}

    @Override public void focusableViewAvailable(View v) {}

    @Override public boolean showContextMenuForChild(View originalView) {
        return false;
    }

    @Override public boolean showContextMenuForChild(View originalView, float x, float y) {
        return false;
    }

    @Override public void createContextMenu(ContextMenu menu) {}

    @Override public ActionMode startActionModeForChild(View originalView,
            ActionMode.Callback callback) {
        return null;
    }

    @Override public ActionMode startActionModeForChild(View originalView,
            ActionMode.Callback callback, int type) {
        return null;
    }

    @Override public void childDrawableStateChanged(View child) {}

    @Override public void requestDisallowInterceptTouchEvent(boolean disallowIntercept) {}

    @Override public boolean requestChildRectangleOnScreen(View child, Rect rectangle,
            boolean immediate) {
        return false;
    }

    @Override public boolean requestSendAccessibilityEvent(View child, AccessibilityEvent event) {
        return false;
    }

    @Override public void childHasTransientStateChanged(View child, boolean hasTransientState) {}

    @Override public void requestFitSystemWindows() {}

    @Override public ViewParent getParentForAccessibility() {
        return null;
    }

    @Override public void notifySubtreeAccessibilityStateChanged(View child, View source,
            int changeType) {}

    @Override public boolean canResolveLayoutDirection() {
        return true;
    }

    @Override public boolean isLayoutDirectionResolved() {
        return true;
    }

    @Override public int getLayoutDirection() {
        return View.LAYOUT_DIRECTION_LTR;  // View.LAYOUT_DIRECTION_RESOLVED_DEFAULT
    }

    @Override public boolean canResolveTextDirection() {
        return true;
    }

    @Override public boolean isTextDirectionResolved() {
        return true;
    }

    @Override public int getTextDirection() {
        return View.TEXT_DIRECTION_FIRST_STRONG;  // View.TEXT_DIRECTION_RESOLVED_DEFAULT
    }

    @Override public boolean canResolveTextAlignment() {
        return true;
    }

    @Override public boolean isTextAlignmentResolved() {
        return true;
    }

    @Override public int getTextAlignment() {
        return View.TEXT_ALIGNMENT_GRAVITY;  // View.TEXT_ALIGNMENT_RESOLVED_DEFAULT
    }

    @Override public boolean onStartNestedScroll(View child, View target, int nestedScrollAxes) {
        return false;
    }

    @Override public void onNestedScrollAccepted(View child, View target, int nestedScrollAxes) {}

    @Override public void onStopNestedScroll(View target) {}

    @Override public void onNestedScroll(View target, int dxConsumed, int dyConsumed,
            int dxUnconsumed, int dyUnconsumed) {}

    @Override public void onNestedPreScroll(View target, int dx, int dy, int[] consumed) {}

    @Override public boolean onNestedFling(View target, float velocityX, float velocityY,
            boolean consumed) {
        return false;
    }

    @Override public boolean onNestedPreFling(View target, float velocityX, float velocityY) {
        return false;
    }

    @Override public boolean onNestedPrePerformAccessibilityAction(View target, int action,
            Bundle arguments) {
        return false;
    }
}
