class SyncBot extends AIInfo {
	function GetAuthor()      { return "fork tools"; }
	function GetName()        { return "SyncBot"; }
	function GetShortName()   { return "SYNB"; }
	function GetDescription() { return "Builds bus and train lines and keeps sending commands, for fork/tools/synccheck.py."; }
	function GetVersion()     { return 1; }
	function GetAPIVersion()  { return "17"; }
	function GetDate()        { return "2026-12-23"; }
	function CreateInstance() { return "SyncBot"; }
	function UseAsRandomAI()  { return false; }
}

RegisterAI(SyncBot());
