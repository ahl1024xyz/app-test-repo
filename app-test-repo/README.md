# app-test-repo

A tiny Debian-style APT repository for testing dpkg-for-windows.

## Publish

Push this directory to a **public** GitHub repository named `app-test-repo`.
Replace `<OWNER>` in `repo.json` with the GitHub account or organization that
owns the repository.

## Configure the client

Copy `repo.json` into the APT configuration directory, normally
`C:\dpkg\apt\repo.json`, then run:

```bat
apt.exe update
apt.exe search hello-dpkg
apt.exe install hello-dpkg
apt.exe list --installed
apt.exe remove hello-dpkg
```

The test package installs a text file under the configured `DPKG_ROOT`.

This repository currently publishes the `stable/main/binary-amd64` index path
expected by the initial APT implementation.
