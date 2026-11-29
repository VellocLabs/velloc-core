; Copyright 2026 VellocLabs
; Use of this source code is governed by the Apache License, Version 2.0,
; which can be found in the LICENSE file.
;
; Whether a beta installer has to remove the installed product first.

!include "LogicLib.nsh"
!include "WordFunc.nsh"
!include "installer_channel.nsh"

; Sets _out to 1 when all of these hold, else to 0:
;   - _name (the installer's file name) selects the beta channel;
;   - _pv (the installed version) is not empty;
;   - _pv is on the composed scheme (first dotted field < 100);
;   - _pv is the same as or newer than _version (this installer's version).
; _out must not be the variable holding _pv or _version.
!macro BETA_UNINSTALL_FIRST _out _name _pv _version
  !insertmacro INSTALLER_CHANNEL_FROM_NAME ${_out} "${_name}"
  ${If} ${_out} == "beta"
  ${AndIf} "${_pv}" != ""
    ${WordFind} "${_pv}" "." "+1" ${_out}
    ${If} ${_out} < 100
      ${VersionCompare} "${_pv}" "${_version}" ${_out}
      ${If} ${_out} == 2
        StrCpy ${_out} 0
      ${Else}
        StrCpy ${_out} 1
      ${EndIf}
    ${Else}
      StrCpy ${_out} 0
    ${EndIf}
  ${Else}
    StrCpy ${_out} 0
  ${EndIf}
!macroend
