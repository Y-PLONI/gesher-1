# Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../../../tools/package/gesher-repair-protected-permissions.ps1')
Initialize-GesherPermissionRepair
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class PermissionRepairFixture {
    [StructLayout(LayoutKind.Sequential, Pack=4)] struct Privilege { public uint Count; public long Luid; public uint Attributes; }
    [StructLayout(LayoutKind.Sequential)] struct Security { public int Length; public IntPtr Descriptor; public int Inherit; }
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr value);
    [DllImport("advapi32.dll", SetLastError=true)] static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool LookupPrivilegeValue(string system, string name, out long luid);
    [DllImport("advapi32.dll", SetLastError=true)] static extern bool AdjustTokenPrivileges(IntPtr token, bool disable, ref Privilege state, uint length, out Privilege previous, out uint returned);
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool ConvertStringSecurityDescriptorToSecurityDescriptor(string text, uint revision, out IntPtr descriptor, out uint length);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool CreateDirectory(string path, ref Security security);
    public static void Directory(string path, string sddl) {
        if (Marshal.SizeOf(typeof(Privilege)) != 16 || Marshal.OffsetOf(typeof(Privilege), "Luid").ToInt32() != 4)
            throw new InvalidOperationException("TOKEN_PRIVILEGES fixture layout differs from Windows ABI");
        IntPtr token; if (!OpenProcessToken(GetCurrentProcess(), 0x28, out token)) throw new Win32Exception();
        Privilege previous = new Privilege(); bool changed = false;
        try {
            long luid; if (!LookupPrivilegeValue(null, "SeRestorePrivilege", out luid)) throw new Win32Exception();
            var requested = new Privilege { Count=1, Luid=luid, Attributes=2 }; uint returned;
            if (!AdjustTokenPrivileges(token, false, ref requested, (uint)Marshal.SizeOf(typeof(Privilege)), out previous, out returned) || Marshal.GetLastWin32Error() != 0) throw new Win32Exception();
            changed = true;
            IntPtr descriptor; uint length;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptor(sddl, 1, out descriptor, out length)) throw new Win32Exception();
            try {
                var security = new Security { Length=Marshal.SizeOf(typeof(Security)), Descriptor=descriptor };
                if (!CreateDirectory(path, ref security)) throw new Win32Exception();
            } finally { LocalFree(descriptor); }
        } finally {
            if (changed) { Privilege ignored; uint size; AdjustTokenPrivileges(token, false, ref previous, 0, out ignored, out size); }
            CloseHandle(token);
        }
    }
}
'@
function Assert-Repair([bool] $Condition, [string] $Message) { if (-not $Condition) { throw $Message } }
$desktop = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$runtime = 'S-1-5-80-3431330174-1621160175-1968007349-1032732374-2992540973'
$package = 'S-1-15-2-1244526261-198042309-1900378226-2254857800-999549565-4158126535-3692790379'
$basic = '(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)'
$explorer = "(A;OICI;FA;;;$desktop)"
$runtimeAce = "(A;;0x1000a0;;;$runtime)(A;;0x1000a0;;;$package)"
$fixture = Join-Path $env:TEMP ('gesher-permission-repair-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($fixture)
function New-RepairRoot([string] $Name, [string] $Sddl) {
    $anchor = Join-Path $fixture $Name
    [void][IO.Directory]::CreateDirectory($anchor)
    [PermissionRepairFixture]::Directory((Join-Path $anchor 'Gesher Protected Android'), $Sddl)
    return $anchor
}
function Assert-Refused([string] $Anchor, [string] $Sid = $desktop) {
    $root = Join-Path $Anchor 'Gesher Protected Android'
    $before = (Get-Acl -LiteralPath $root).Sddl
    $filesBefore = @(Get-ChildItem -LiteralPath $root -Force).Count
    $failed = $false
    try { [void][GesherPermissionRepair]::RepairAtAnchor($Anchor, $Sid, $runtime) } catch { $failed = $true }
    Assert-Repair $failed 'Unsafe fixture was not refused'
    Assert-Repair ((Get-Acl -LiteralPath $root).Sddl -ceq $before) 'Refused repair changed root security'
    Assert-Repair (@(Get-ChildItem -LiteralPath $root -Force).Count -eq $filesBefore) 'Refused repair created files'
}
try {
    $anchor = New-RepairRoot success "O:SYG:SYD:PAI$basic$explorer$runtimeAce"
    $root = Join-Path $anchor 'Gesher Protected Android'
    $child = Join-Path $root 'unprotected-child'
    [void][IO.Directory]::CreateDirectory($child)
    $document = Join-Path $child 'user-data.bin'
    [IO.File]::WriteAllBytes($document, [byte[]](0..255))
    $childBefore = (Get-Acl -LiteralPath $child).Sddl
    $fileBefore = (Get-Acl -LiteralPath $document).Sddl
    $rootBefore = (Get-Acl -LiteralPath $root).Sddl
    $beforeDescriptor = [Security.AccessControl.RawSecurityDescriptor]::new($rootBefore)
    $beforeOwnerDacl = $beforeDescriptor.GetSddlForm([Security.AccessControl.AccessControlSections]::Owner -bor [Security.AccessControl.AccessControlSections]::Access)
    $backup = [GesherPermissionRepair]::RepairAtAnchor($anchor, $desktop, $runtime)
    $after = Get-Acl -LiteralPath $root
    Assert-Repair ($after.Owner -eq 'NT AUTHORITY\SYSTEM' -or $after.GetOwner([Security.Principal.SecurityIdentifier]).Value -eq 'S-1-5-18') 'SYSTEM owner changed'
    $aces = @($after.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]))
    Assert-Repair (@($aces | Where-Object { $_.IdentityReference.Value -eq $desktop }).Count -eq 0) 'Explorer grant remains'
    Assert-Repair (@($aces | Where-Object { $_.IdentityReference.Value -eq $runtime -or $_.IdentityReference.Value -eq $package }).Count -eq 2) 'Runtime or package grant changed'
    Assert-Repair $after.AreAccessRulesProtected 'Protected DACL changed'
    Assert-Repair ((Get-Acl -LiteralPath $child).Sddl -ceq $childBefore) 'Descendant directory DACL changed'
    Assert-Repair ((Get-Acl -LiteralPath $document).Sddl -ceq $fileBefore) 'Descendant file DACL changed'
    Assert-Repair ([Convert]::ToBase64String([IO.File]::ReadAllBytes($document)) -ceq [Convert]::ToBase64String([byte[]](0..255))) 'Application content changed'
    Assert-Repair ([IO.File]::ReadAllText($backup).Contains($beforeOwnerDacl)) 'Exact previous security missing from durable backup'
    $backupAcl = Get-Acl -LiteralPath $backup
    Assert-Repair $backupAcl.AreAccessRulesProtected 'Backup permissions inherit from the damaged root'
    foreach ($ace in $backupAcl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
        Assert-Repair ($ace.IdentityReference.Value -in @('S-1-5-18','S-1-5-32-544','S-1-3-4')) 'Backup has an untrusted grant'
    }
    $plain = New-RepairRoot 'protected-without-auto-inherited-flag' "O:SYG:SYD:P$basic$explorer$runtimeAce"
    $plainBackup = [GesherPermissionRepair]::RepairAtAnchor($plain, $desktop, $runtime)
    Assert-Repair ([IO.File]::Exists($plainBackup)) 'Protected-DACL repair did not retain a backup'
    Assert-Repair (Get-Acl -LiteralPath (Join-Path $plain 'Gesher Protected Android')).AreAccessRulesProtected 'Protected-DACL fixture lost its boundary'
    Write-Output ("Root DACL auto-inherited metadata before/after: {0}/{1}; protected boundary preserved" -f
        [bool]($beforeDescriptor.ControlFlags -band [Security.AccessControl.ControlFlags]::DiscretionaryAclAutoInherited),
        [bool]([Security.AccessControl.RawSecurityDescriptor]::new($after.Sddl).ControlFlags -band [Security.AccessControl.ControlFlags]::DiscretionaryAclAutoInherited))
    Assert-Refused $anchor # A second invocation must not reset a healthy root.
    Assert-Refused (New-RepairRoot 'wrong-sid' "O:SYG:SYD:P$basic$explorer$runtimeAce") 'S-1-5-21-1-2-3-1001'
    Assert-Refused (New-RepairRoot 'unknown-trustee' "O:SYG:SYD:P$basic$explorer$runtimeAce(A;;FR;;;BU)")
    Assert-Refused (New-RepairRoot 'unexpected-rights' "O:SYG:SYD:P$basic(A;OICI;FR;;;$desktop)$runtimeAce")
    Assert-Refused (New-RepairRoot 'unexpected-flags' "O:SYG:SYD:P$basic(A;;FA;;;$desktop)$runtimeAce")
    Assert-Refused (New-RepairRoot 'broad-package' "O:SYG:SYD:P$basic$explorer(A;;FA;;;$package)")
    Assert-Refused (New-RepairRoot 'wrong-owner' "O:BAG:SYD:P$basic$explorer$runtimeAce")
    Assert-Refused (New-RepairRoot 'unprotected' "O:SYG:SYD:$basic$explorer$runtimeAce")
    $target = New-RepairRoot 'junction-target' "O:SYG:SYD:P$basic$explorer$runtimeAce"
    $linkedAnchor = Join-Path $fixture 'linked-anchor'
    $null = New-Item -ItemType Junction -Path $linkedAnchor -Target $target
    try {
        Assert-Refused $linkedAnchor
    } finally { (Get-Item -LiteralPath $linkedAnchor -Force).Delete() }
    $containerAnchor = Join-Path $fixture 'linked-container'
    [void][IO.Directory]::CreateDirectory($containerAnchor)
    $containerLink = Join-Path $containerAnchor 'Gesher Protected Android'
    $null = New-Item -ItemType Junction -Path $containerLink -Target (Join-Path $target 'Gesher Protected Android')
    try {
        Assert-Refused $containerAnchor
    } finally { (Get-Item -LiteralPath $containerLink -Force).Delete() }
    Write-Output 'Protected permission repair: exact grant removed; backup, data, descendant ACLs, trust boundaries and reparse refusal passed.'
} finally { Remove-Item -LiteralPath $fixture -Recurse -Force -ErrorAction SilentlyContinue }
