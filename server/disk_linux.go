package main

import "golang.org/x/sys/unix"

func capacity(path string) (int64, int64) {
	var s unix.Statfs_t
	must(unix.Statfs(path, &s))
	return int64(s.Blocks) * int64(s.Bsize), int64(s.Bavail) * int64(s.Bsize)
}
