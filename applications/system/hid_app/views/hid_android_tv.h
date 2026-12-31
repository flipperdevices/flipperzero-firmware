#pragma once

#include <gui/view.h>

typedef struct Hid Hid;
typedef struct HidAndroidTv HidAndroidTv;

HidAndroidTv* hid_android_tv_alloc(Hid* hid);

void hid_android_tv_free(HidAndroidTv* hid_android_tv);

View* hid_android_tv_get_view(HidAndroidTv* hid_android_tv);

void hid_android_tv_set_connected_status(HidAndroidTv* hid_android_tv, bool connected);

void hid_android_tv_set_orientation(HidAndroidTv* hid_android_tv, bool vertical);
