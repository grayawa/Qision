// SPDX-License-Identifier: GPL-3.0-or-later

package main

import "testing"

// visionOS has a crown and no touch screen, the phone the other way round.
func TestVisionInputServices(t *testing.T) {
	build := func(model string) *regNode {
		return buildRegistry(&dtNode{props: []dtProp{{name: "name", value: []byte("device-tree\x00")},
			{name: "model", value: []byte(model + "\x00")}}}, false)
	}
	reg := build(visionDevice)
	if findRegNode(reg, "touchscreen") != nil {
		t.Error("visionOS has a touch screen")
	}
	// What SurfBoard matches for the crown's turns.
	n := findRegNode(reg, "crown")
	if n == nil {
		t.Fatal("no crown on visionOS")
	}
	for k, want := range map[string]vNum{"PrimaryUsagePage": 0xff0b, "PrimaryUsage": 1} {
		if v, _ := n.props.get(k); v != want {
			t.Errorf("the crown's %s = %v, want %#x", k, v, uint64(want))
		}
	}
	if v, _ := n.props.get("Built-In"); v != vBool(true) {
		t.Errorf("the crown's Built-In = %v", v)
	}
	reg = build("iPhone14,7")
	if findRegNode(reg, "touchscreen") == nil || findRegNode(reg, "crown") != nil {
		t.Error("the phone's services changed")
	}
}
