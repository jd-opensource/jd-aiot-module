' Launch JOYINSIDE Simulator GUI (no console window).
' NOTE: keep this file pure ASCII - VBScript parses .vbs as ANSI,
' UTF-8 Chinese comments/strings would corrupt the syntax.
' WScript.Shell.Run does NOT reliably search PATH, so first resolve the full
' path to pythonw.exe via a hidden `where`, then run cloud_sim.py windowed.
Option Explicit
Dim sh, fso, scriptDir, tmp, pyw, f, line
Set sh  = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
scriptDir = fso.GetParentFolderName(WScript.ScriptFullName)

tmp = sh.ExpandEnvironmentStrings("%TEMP%") & "\_cloudsim_pyw.txt"
' 0 = hidden window (no flash), True = wait for completion
sh.Run "cmd /c where pythonw > """ & tmp & """ 2>nul", 0, True

pyw = ""
If fso.FileExists(tmp) Then
    Set f = fso.OpenTextFile(tmp, 1)
    Do While Not f.AtEndOfStream
        line = Trim(f.ReadLine())
        If pyw = "" And Len(line) > 0 Then pyw = line
    Loop
    f.Close
    fso.DeleteFile tmp
End If

If pyw = "" Then
    MsgBox "pythonw.exe not found. Install Python and add it to PATH.", 16, "JOYINSIDE Simulator"
    WScript.Quit 1
End If

sh.CurrentDirectory = scriptDir
sh.Run """" & pyw & """ """ & scriptDir & "\cloud_sim.py""", 0, False
