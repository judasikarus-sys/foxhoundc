program frame_log;

{$mode objfpc}{$H+}

uses SysUtils;

const Marker = 'frame times: ';

function Take(var Text: String; const Delimiter: String; out Part: String): Boolean;
var At: SizeInt;
begin
  At := Pos(Delimiter, Text);
  Result := At > 1;
  if not Result then Exit;
  Part := Copy(Text, 1, At - 1);
  Delete(Text, 1, At + Length(Delimiter) - 1);
end;

function Parse(Text: String; out Frames, Over50, Over100: Int64; out Longest: Double): Boolean;
var At, Code: SizeInt;
    Part: String;
begin
  Result := False;
  At := Pos(Marker, Text);
  if At = 0 then Exit;
  Delete(Text, 1, At + Length(Marker) - 1);
  if not Take(Text, ' frames,', Part) then Exit;
  Val(Part, Frames, Code);
  if (Code <> 0) or (Frames <= 0) then Exit;
  if not Take(Text, ', longest ', Part) then Exit;
  if not Take(Text, '; ', Part) then Exit;
  Val(Part, Longest, Code);
  if (Code <> 0) or not (Longest >= 0) then Exit;
  if not Take(Text, ' over 50 ms, ', Part) then Exit;
  Val(Part, Over50, Code);
  if (Code <> 0) or (Over50 < 0) or (Over50 > Frames) then Exit;
  if not Take(Text, ' over 100 ms', Part) then Exit;
  Val(Part, Over100, Code);
  Result := (Code = 0) and (Over100 >= 0) and (Over100 <= Over50);
end;

var Log: TextFile;
    Line: String;
    Windows: Int64 = 0;
    Rejected: Int64 = 0;
    TotalFrames: Int64 = 0;
    Total50: Int64 = 0;
    Total100: Int64 = 0;
    Frames, Over50, Over100: Int64;
    Longest: Double;
    Worst: Double = 0;
begin
  if ParamCount <> 1 then
  begin
    WriteLn(StdErr, 'Usage: frame-log <foxhound.log>');
    Halt(2);
  end;
  AssignFile(Log, ParamStr(1));
  try
    Reset(Log);
    try
      while not Eof(Log) do
      begin
        ReadLn(Log, Line);
        if Pos(Marker, Line) = 0 then Continue;
        if not Parse(Line, Frames, Over50, Over100, Longest) then
        begin
          Inc(Rejected);
          Continue;
        end;
        if (Frames > High(Int64) - TotalFrames) or (Over50 > High(Int64) - Total50)
          or (Over100 > High(Int64) - Total100) then
          raise ERangeError.Create('Frame totals exceed signed 64-bit range');
        Inc(Windows);
        Inc(TotalFrames, Frames);
        Inc(Total50, Over50);
        Inc(Total100, Over100);
        if Longest > Worst then Worst := Longest;
      end;
    finally
      CloseFile(Log);
    end;
  except
    on E: Exception do
    begin
      WriteLn(StdErr, E.Message);
      Halt(2);
    end;
  end;
  WriteLn('Windows: ', Windows, '  malformed: ', Rejected, '  frames: ', TotalFrames);
  WriteLn('Over 50 ms: ', Total50, '  over 100 ms: ', Total100, '  worst ms: ', Worst:0:1);
  if Windows = 0 then Halt(1);
end.
