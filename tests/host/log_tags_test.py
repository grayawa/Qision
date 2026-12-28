#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/check-log-tags.py finds a tag of ours that the shared logs would leave out."""
import importlib.util
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("check_log_tags", ROOT / "scripts/check-log-tags.py")
tags = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tags)

LISTED = {"One", "Two", "libc"}
GOOD_JAVA = {"a/One.java": 'class One { static final String TAG = "One"; void f() { Log.w(TAG, "x"); } }',
             "a/Child.java": 'class Child extends One { void f() { Log.i(TAG, "x"); Log.e(One.TAG, "x"); } }'}
GOOD_NATIVE = {"b/two.c": '#define TAG "Two"\n#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)\n'}


def count(java, native, listed=LISTED):
    return len(tags.problems(java, native, listed)[1])


assert count(GOOD_JAVA, GOOD_NATIVE) == 0
assert count({**GOOD_JAVA, "a/New.java": 'class New { void f() { Log.w("New", "x"); } }'}, GOOD_NATIVE) == 1
assert count({**GOOD_JAVA, "a/New.java": 'class New { void f(String t) { Log.w(t + "x", "x"); } }'}, GOOD_NATIVE) == 1
assert count(GOOD_JAVA, {**GOOD_NATIVE, "b/new.c": '__android_log_print(ANDROID_LOG_WARN, "New", "x");'}) == 1
assert count(GOOD_JAVA, GOOD_NATIVE, LISTED | {"Gone"}) == 1
assert tags.shared('static final String[] TAGS = {\n "One", "Two",\n "libc", };') == LISTED
print("log_tags_test: ok")
