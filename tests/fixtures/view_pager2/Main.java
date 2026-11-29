// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the androidx ViewPager2 and RecyclerView APIs as their
// documentation describes them (AOSP prebuilts, Apache-2.0). No GPL-3.0 sources.
//
// A vertical ViewPager2 whose pages get their content only once they are selected, as
// Spotify's video feed does: the page callback marks the selected page as having content and
// tells the adapter that page and its neighbours changed (notifyItemRangeChanged), and the
// adapter binds a page with content as a red view, without as nothing. ViewPager2 reports the
// first page selected from RecyclerView's first layout (onScrolled), so the adapter is told
// while the RecyclerView is in its own layout.
//
// 3 s in, it logs `VP2: page 0 binds=N content=yes|no` and exits.
package com.acl.viewpager2;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;

import androidx.recyclerview.widget.RecyclerView;
import androidx.viewpager2.widget.ViewPager2;

public class Main extends Activity {
    static final boolean[] sHasContent = new boolean[3];
    static final int[] sBinds = new int[3];

    static void log(String s) {
        Log.i("acl", "VP2: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final ViewPager2 pager = new ViewPager2(this);
        final Pages pages = new Pages();
        pager.setOrientation(ViewPager2.ORIENTATION_VERTICAL);
        pager.setAdapter(pages);
        pager.registerOnPageChangeCallback(new ViewPager2.OnPageChangeCallback() {
            @Override public void onPageSelected(int position) {
                log("onPageSelected " + position);
                sHasContent[position] = true;
                pages.notifyItemRangeChanged(position - 1, 3);
            }
        });
        setContentView(pager);
        new Handler(getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                final RecyclerView rv = (RecyclerView) pager.getChildAt(0);
                final View page = rv.getChildCount() > 0 ? rv.getChildAt(0) : null;
                final boolean content = page instanceof ViewGroup
                        && ((ViewGroup) page).getChildCount() > 0;
                log("page 0 binds=" + sBinds[0] + " content=" + (content ? "yes" : "no"));
                System.exit(0);
            }
        }, 3000);
    }

    static final class Pages extends RecyclerView.Adapter<RecyclerView.ViewHolder> {
        @Override public int getItemCount() {
            return 3;
        }

        @Override public RecyclerView.ViewHolder onCreateViewHolder(ViewGroup parent, int type) {
            final FrameLayout page = new FrameLayout(parent.getContext());
            page.setLayoutParams(new RecyclerView.LayoutParams(-1, -1));
            return new RecyclerView.ViewHolder(page) {};
        }

        @Override public void onBindViewHolder(RecyclerView.ViewHolder holder, int position) {
            final FrameLayout page = (FrameLayout) holder.itemView;
            page.removeAllViews();
            if (sHasContent[position]) {
                final View content = new View(page.getContext());
                content.setBackgroundColor(0xFFC02020);
                page.addView(content, new FrameLayout.LayoutParams(-1, -1));
            }
            sBinds[position]++;
        }
    }
}
