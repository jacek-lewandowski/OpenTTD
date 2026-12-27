class LongRoute extends AIInfo {
	function GetAuthor()      { return "fork tools"; }
	function GetName()        { return "LongRoute"; }
	function GetShortName()   { return "LONG"; }
	function GetDescription() { return "Sends a train, a road vehicle and a ship over very long routes, for fork/tools/longroute.py."; }
	function GetVersion()     { return 1; }
	function GetAPIVersion()  { return "17"; }
	function GetDate()        { return "2026-12-26"; }
	function CreateInstance() { return "LongRoute"; }
	function UseAsRandomAI()  { return false; }

	function GetSettings() {
		this.AddSetting({name = "broken", description = "Cut every route, to see them reported lost",
				min_value = 0, max_value = 1, default_value = 0, flags = 0});
	}
}

RegisterAI(LongRoute());
