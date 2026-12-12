# s3cmd for Total Commander and Double Commander

`s3cmd` is a WFX file-system plugin that puts Amazon S3 in Total Commander.
Also works in Double Commander on both Linux and Windows.
It uses standard AWS profiles, so it does not keep a separate copy of your credentials.

The plugin has a simple path: AWS profile, S3 bucket, then object(s).

## Install

Choose the release ZIP for your platform: `win32` for 32-bit Windows, `win64` for 64-bit Windows, or `linux64` for 64-bit Linux (Double Commander).
Windows packages contain `s3cmd.wfx` (32-bit) or `s3cmd.wfx64` (64-bit), `pluginst.inf`, this README, and icon licenses.
Linux packages contain `s3cmd.wfx`, this README, and icon licenses.

In Total Commander on Windows:

1. Open the release ZIP in Total Commander.
2. Accept the plugin installation prompt from `pluginst.inf`.

You can also install the plugin manually in Total Commander or Double Commander:

1. Extract the release ZIP.
2. Open Configuration > Options > Plugins.
3. Select File system plugins (.WFX).
4. Select Configure (Total Commander) or Add (Double Commander).
5. Add `s3cmd.wfx` (32-bit Windows or Linux) or `s3cmd.wfx64` (64-bit Windows).

## Configure AWS access

The plugin uses the standard AWS SDK credential chain and AWS shared profile files.
Create profiles before you open the plugin. You can use the AWS CLI or edit the standard
AWS profile files manually.

For access keys, configure a named profile:

```powershell
aws configure --profile work
```

For AWS IAM Identity Center (SSO), run this command:

```powershell
aws configure sso --profile work
```

The profile must reference an `[sso-session]` section.

By default, when an SSO session is missing or expired, the plugin opens the AWS PKCE browser login flow,
receives the callback on `127.0.0.1`, and stores the token in the standard AWS SSO cache.
If PKCE fails, the plugin offers device-code login as a fallback.

## Use

1. Open Network Neighborhood (`\\`) in Total Commander.
2. Open S3.
3. Open an AWS profile.
4. Open a bucket.
5. Use the usual Total Commander copy, move, rename, create-directory, and delete commands.

Plugin paths have this form:

```text
\\profile\\bucket\\object
```

If bucket listing fails and the profile has no registered buckets, the plugin shows a registration hint once per profile.
When bucket listing fails, open `_Add existing bucket_` in the profile and enter the bucket name.
The plugin finds its region or asks you to enter it. Registration only stores the bucket locally.

At profile level, F7 creates an S3 bucket and registers it locally.
The Create bucket dialog starts with the Global namespace and the AWS profile's region.
Choose a region from the editable dropdown, or type a region code.
Select Account regional to reserve the name for your AWS account and selected region.
The plugin obtains your account ID and previews the full name, such as `test-111122223333-eu-west-1-an`.
Change the region to update the preview before you select Create.
F8 or Delete deletes a bucket from AWS only if it is empty, including all object versions and delete markers.
The plugin never deletes bucket contents as part of a bucket deletion.

The plugin exposes `Region` for buckets, folders, and objects, and `Storage class` plus `ETag` for objects as Total Commander content fields. Add them to a custom-column view when needed.

Select Properties for a bucket, object, or folder to copy its real `s3://` address.
Bucket and object properties show their region and tags.
For a locally registered bucket, select Unregister in Properties to remove it from the local list without deleting it in AWS.
Object properties also show size, modification time, storage class, ETag, and object metadata from `HeadObject` (such as content type, encryption, checksums, version ID, restore status, and custom metadata).
For an object, select an expiry duration and Generate link to create a presigned download URL.

## Features

- Lists the default profile and named profiles from the AWS configuration and credentials files.
- Uses the standard AWS credential chain.
- Supports AWS CLI profiles and IAM Identity Center sessions.
- Lists all accessible buckets with paginated `ListBuckets` requests.
- Uses registered buckets as a fallback when an account cannot call `ListBuckets`.
- Finds and caches each bucket region for region-correct S3 requests.
- Lists objects and directory prefixes with pagination, file sizes, and modification times.
- Downloads objects through a sibling `.s3cmddownload` file, then replaces the destination after a successful transfer.
- Uploads objects with overwrite protection and automatic `Content-Type` detection.
- Reports upload and download progress and supports cancellation from Total Commander.
- Advertises background upload and download support to compatible hosts.
- Supports move operations between S3 and the local file system. The source is removed only after a successful transfer.
- Copies, renames, and moves objects inside S3 with server-side `CopyObject` requests.
- Copies objects across buckets when the target profile can read the source bucket.
- Moves objects across profiles when the source profile can also delete the source object.
- Deletes objects and directory markers.
- Creates S3 directory markers for directories created with F7.
- Removes a directory marker only after the directory contents are removed.
- Registers existing buckets when automatic bucket discovery is unavailable.
- Creates S3 buckets in a selected region and deletes empty buckets.
- Exposes `Region`, `Storage class`, and `ETag` as content fields.
- Shows S3 addresses, metadata, and tags in a native Properties dialog.
- Generates presigned object download links with a selected expiry duration.
- Reuses S3 clients and supports concurrent background transfers during one plugin session.
- Resumes interrupted downloads only while the source object still has the recorded ETag.

## Configuration file

The plugin stores its own configuration in `%APPDATA%\s3cmd\s3cmd.toml`
On Unix builds, it uses `$XDG_CONFIG_HOME/s3cmd/s3cmd.toml` or `~/.config/s3cmd/s3cmd.toml`.
This file is created when the plugin stores a registered bucket. Otherwise, it might not exist.
Interrupted-download state is stored separately in `resume.toml` in the same directory.

Set `AwsLogLevel` under `[settings]` to control which AWS SDK messages are sent to the debugger.
The level defaults to `Info`.

```toml
[settings]
# Off, Fatal, Error, Warn, Info, Debug, or Trace
AwsLogLevel = "Debug"
# Use EC2 instance metadata for region and credentials.
EnableIMDS = false
```

To use device-code login directly, set `PreferSsoDeviceCode` under `[settings]`:

```toml
[settings]
PreferSsoDeviceCode = true
```

The default is `false`, which selects PKCE with device-code fallback.
Restart the file manager after changing this setting.

EC2 instance metadata access is disabled by default, for both IMDSv1 and IMDSv2.
`EnableIMDS = false` has the same effect as `AWS_EC2_METADATA_DISABLED=true`
but just for the plugin - without changing the plugin host environment.
Set `EnableIMDS = true` to let the AWS SDK use it to look up the region and credentials.
This setting does not override `AWS_EC2_METADATA_DISABLED=true`.

## Limitations

- Upload resume and multipart transfer are not supported.
- A single upload cannot exceed 5 GiB.
- S3 copy, rename, and move operations cannot exceed 5 GiB.
- S3 copy, rename, and move progress changes directly from 0% to 100%.
- Directory rename and directory move are not supported.
- Bucket creation and deletion support general-purpose S3 buckets only.

## Build

The project requires CMake 3.24 or newer, Ninja, and a C++20 compiler (MSVC or Clang on Windows; GCC or Clang on Linux).
The checked-in presets select the compiler, platform, and build type (`msvc-*`, `clang-windows-*`, `gcc-*`, and `clang-*`).
You can add a package manager with a local preset. For vcpkg, you can also pass its toolchain directly.

For reusable combinations, create `CMakeUserPresets.json` in the project root. For example:

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "msvc-release-vcpkg",
      "inherits": ["msvc-release", ":vcpkg"]
    },
    {
      "name": "msvc-debug-vcpkg",
      "inherits": ["msvc-debug", ":vcpkg"]
    },
    {
      "name": "gcc-release-vcpkg",
      "inherits": ["gcc-release", ":vcpkg"]
    },
    {
      "name": "gcc-debug-vcpkg",
      "inherits": ["gcc-debug", ":vcpkg"]
    },
    {
      "name": "msvc-release-conan",
      "inherits": ["msvc-release", ":conan"]
    },
    {
      "name": "gcc-release-conan",
      "inherits": ["gcc-release", ":conan"]
    }
  ]
}
```

You can combine any compiler preset with either package-manager preset in the same way.

### Build with vcpkg

You do not need a combined preset for vcpkg. On Windows, set `VCPKG_ROOT` in a Visual Studio developer shell:

```powershell
$env:VCPKG_ROOT = "C:\src\vcpkg"
cmake --preset msvc-release --toolchain "$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build/msvc-release --target package
```

On Linux:

```bash
export VCPKG_ROOT=/path/to/vcpkg
cmake --preset gcc-release --toolchain "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build/gcc-release --target package
```

If you prefer a shorter, reusable configure command, use a combined preset such as `msvc-release-vcpkg` or `gcc-release-vcpkg` from the earlier example.

### Build with Conan

Install Conan 2.0.5 or newer. Create its default profile once. Then run a local preset (for example `msvc-release-conan` on Windows or `gcc-release-conan` on Linux):

```bash
python -m pip install "conan>=2.0.5"
conan profile detect --force
cmake --preset gcc-release-conan
cmake --build build/gcc-release-conan --target package
```

The CMake Conan provider installs the dependencies from `conanfile.txt` and builds missing packages.

### Run the unit tests

Pass the vcpkg toolchain to a debug preset (`msvc-debug` on Windows or `gcc-debug` / `clang-debug` on Linux):

```bash
cmake --preset gcc-debug --toolchain "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build/gcc-debug
ctest --test-dir build/gcc-debug -L unit --output-on-failure
```
