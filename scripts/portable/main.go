// The portable launcher keeps Qt and its plugins replaceable via --extract.
package main

import (
	"archive/zip"
	"bytes"
	_ "embed"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"syscall"
)

//go:embed payload.zip
var payload []byte

var entry = "qatention"

func unpack(root string) error {
	archive, err := zip.NewReader(bytes.NewReader(payload), int64(len(payload)))
	if err != nil {
		return err
	}
	for _, f := range archive.File {
		if !filepath.IsLocal(f.Name) {
			return fmt.Errorf("invalid path %q", f.Name)
		}
		path := filepath.Join(root, f.Name)
		if f.FileInfo().IsDir() {
			if err := os.MkdirAll(path, 0700); err != nil {
				return err
			}
			continue
		}
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			return err
		}
		if err := extractFile(f, path); err != nil {
			return err
		}
	}
	return nil
}

func extractFile(f *zip.File, path string) error {
	src, err := f.Open()
	if err != nil {
		return err
	}
	defer src.Close()
	if f.Mode()&os.ModeSymlink != 0 {
		// Allow framework links within a subtree, never traversal out of it.
		link, err := io.ReadAll(src)
		if err != nil {
			return err
		}
		target := string(link)
		if !filepath.IsLocal(target) || filepath.Clean(target) != target || target == "." {
			return fmt.Errorf("invalid link %q", target)
		}
		return os.Symlink(target, path)
	}
	dst, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600|f.Mode().Perm()&0100)
	if err != nil {
		return err
	}
	_, err = io.Copy(dst, src)
	return errors.Join(err, dst.Close())
}

func run(args []string) error {
	if len(args) > 0 && args[0] == "--extract" {
		if len(args) != 2 {
			return errors.New("usage: --extract NEW_DIRECTORY")
		}
		if err := os.Mkdir(args[1], 0700); err != nil {
			return err
		}
		return unpack(args[1])
	}
	self, err := os.Executable()
	if err != nil {
		return err
	}
	root, err := os.MkdirTemp("", "qatention-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(root)
	if err := unpack(root); err != nil {
		return err
	}
	name := entry
	dir := "bin"
	if name == "qatention" && len(args) > 0 && args[0] == "--capture" {
		name = "qatention-cli"
		args = args[1:]
	}
	if runtime.GOOS == "darwin" {
		dir = "qatention.app/Contents/MacOS"
	} else if runtime.GOOS == "windows" {
		name += ".exe"
	}
	cmd := exec.Command(filepath.Join(root, dir, name), args...)
	cmd.Env = append(os.Environ(), "QATENTION_PORTABLE_DIR="+filepath.Dir(self))
	cmd.Stdin, cmd.Stdout, cmd.Stderr = os.Stdin, os.Stdout, os.Stderr
	signals := make(chan os.Signal, 1)
	signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(signals)
	if err := cmd.Start(); err != nil {
		return err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	select {
	case err := <-done:
		return err
	case sig := <-signals:
		if runtime.GOOS != "windows" {
			_ = cmd.Process.Signal(sig)
		}
		return <-done
	}
}

func main() {
	if err := run(os.Args[1:]); err != nil {
		var exit *exec.ExitError
		if errors.As(err, &exit) {
			os.Exit(exit.ExitCode())
		}
		fmt.Fprintln(os.Stderr, "QATENtion:", err)
		os.Exit(1)
	}
}
