package main

import "golang.org/x/sys/windows"

func capacity(path string) (int64, int64) {
	p, e := windows.UTF16PtrFromString(path)
	must(e)
	var f, t, a uint64
	must(windows.GetDiskFreeSpaceEx(p, &f, &t, &a))
	return int64(t), int64(f)
}
