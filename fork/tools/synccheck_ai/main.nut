/* The scripted company of fork/tools/synccheck.py. It builds bus and train lines on flat land and then
 * keeps sending commands of many kinds, so that there is always something for the clients to get wrong.
 * It reports what runs in a line that starts with SYNCBOT. */

const ROAD_LINES = 6;
const RAIL_LINES = 4;
const BUSES_PER_LINE = 3;
const ROAD_LENGTH = 24;
const RAIL_LENGTH = 40;

class SyncBot extends AIController {
	passengers = null;
	search = 0;
	roads = null; /* depot of each bus line */
	rails = 0;
	signs = null;

	constructor() {
		this.roads = [];
		this.signs = [];
	}

	function Start();
}

/* First tile of a flat, empty strip of the given length and two rows, going along x. */
function SyncBot::FindStrip(length) {
	for (; this.search < 4000; this.search++) {
		local x = 8 + (this.search % 16) * 60;
		local y = 8 + (this.search / 16) * 4;
		if (x + length >= AIMap.GetMapSizeX() || y + 2 >= AIMap.GetMapSizeY()) continue;
		local height = AITile.GetMaxHeight(AIMap.GetTileIndex(x, y));
		local free = true;
		for (local i = 0; free && i < length; i++) {
			for (local j = 0; free && j < 2; j++) {
				local tile = AIMap.GetTileIndex(x + i, y + j);
				free = AITile.IsBuildable(tile) && AITile.GetSlope(tile) == AITile.SLOPE_FLAT && AITile.GetMaxHeight(tile) == height;
			}
		}
		if (!free) continue;
		this.search++;
		return AIMap.GetTileIndex(x, y);
	}
	return null;
}

function SyncBot::Engine(type, wagon) {
	local list = AIEngineList(type);
	list.Valuate(AIEngine.IsWagon);
	list.KeepValue(wagon ? 1 : 0);
	if (type == AIVehicle.VT_ROAD) {
		list.Valuate(AIEngine.GetRoadType);
		list.KeepValue(AIRoad.ROADTYPE_ROAD);
	} else {
		list.Valuate(AIEngine.CanRunOnRail, AIRail.GetCurrentRailType());
		list.KeepValue(1);
	}
	if (type == AIVehicle.VT_ROAD || wagon) {
		list.Valuate(AIEngine.CanRefitCargo, this.passengers);
		list.KeepValue(1);
	}
	list.Valuate(AIEngine.GetPrice);
	list.Sort(AIList.SORT_BY_VALUE, true);
	return list.Begin();
}

function SyncBot::BuildRoadLine() {
	local start = this.FindStrip(ROAD_LENGTH);
	if (start == null) return;
	local step = AIMap.GetTileIndex(1, 0) - AIMap.GetTileIndex(0, 0);
	local side = AIMap.GetTileIndex(0, 1) - AIMap.GetTileIndex(0, 0);
	local first = start + step;
	local last = start + step * (ROAD_LENGTH - 2);
	local depot = first + side;
	AIRoad.BuildRoadStation(start, first, AIRoad.ROADVEHTYPE_BUS, AIStation.STATION_NEW);
	AIRoad.BuildRoadStation(last + step, last, AIRoad.ROADVEHTYPE_BUS, AIStation.STATION_NEW);
	AIRoad.BuildRoadDepot(depot, first);
	AIRoad.BuildRoad(first, start);
	AIRoad.BuildRoad(first, last);
	AIRoad.BuildRoad(last, last + step);
	AIRoad.BuildRoad(first, depot);
	local bus = AIVehicle.BuildVehicle(depot, this.Engine(AIVehicle.VT_ROAD, false));
	if (!AIVehicle.IsValidVehicle(bus)) return;
	AIOrder.AppendOrder(bus, start, AIOrder.OF_NONE);
	AIOrder.AppendOrder(bus, last + step, AIOrder.OF_NONE);
	AIVehicle.StartStopVehicle(bus);
	for (local i = 1; i < BUSES_PER_LINE; i++) {
		this.Sleep(20);
		local copy = AIVehicle.CloneVehicle(depot, bus, true);
		if (AIVehicle.IsValidVehicle(copy)) AIVehicle.StartStopVehicle(copy);
	}
	this.roads.append(depot);
}

function SyncBot::BuildRailLine() {
	local start = this.FindStrip(RAIL_LENGTH);
	if (start == null) return;
	local step = AIMap.GetTileIndex(1, 0) - AIMap.GetTileIndex(0, 0);
	local near = start + step * 2;
	local far = start + step * (RAIL_LENGTH - 3);
	AIRail.BuildRailDepot(start, start + step);
	AIRail.BuildRail(start, start + step, near);
	AIRail.BuildRailStation(near, AIRail.RAILTRACK_NE_SW, 1, 3, AIStation.STATION_NEW);
	for (local i = 5; i < RAIL_LENGTH - 3; i++) {
		AIRail.BuildRail(start + step * (i - 1), start + step * i, start + step * (i + 1));
	}
	AIRail.BuildRailStation(far, AIRail.RAILTRACK_NE_SW, 1, 3, AIStation.STATION_NEW);
	local train = AIVehicle.BuildVehicle(start, this.Engine(AIVehicle.VT_RAIL, false));
	if (!AIVehicle.IsValidVehicle(train)) return;
	local wagon = AIVehicle.BuildVehicle(start, this.Engine(AIVehicle.VT_RAIL, true));
	if (AIVehicle.IsValidVehicle(wagon)) AIVehicle.MoveWagon(wagon, 0, train, 0);
	AIOrder.AppendOrder(train, near, AIOrder.OF_NONE);
	AIOrder.AppendOrder(train, far, AIOrder.OF_NONE);
	if (AIVehicle.StartStopVehicle(train)) this.rails++;
}

/* One command that changes the map, a vehicle or a list, picked at random. */
function SyncBot::Stir() {
	local tile = AIMap.GetTileIndex(8 + AIBase.RandRange(AIMap.GetMapSizeX() - 16), 8 + AIBase.RandRange(AIMap.GetMapSizeY() - 16));
	local vehicles = AIVehicleList();
	switch (AIBase.RandRange(5)) {
		case 0:
			AITile.PlantTree(tile);
			break;
		case 1:
			if (!AITile.RaiseTile(tile, AITile.SLOPE_N)) AITile.LowerTile(tile, AITile.SLOPE_N);
			break;
		case 2:
			if (this.signs.len() > 5) AISign.RemoveSign(this.signs.remove(0));
			local sign = AISign.BuildSign(tile, "sync " + this.GetTick());
			if (AISign.IsValidSign(sign)) this.signs.append(sign);
			break;
		default:
			if (vehicles.Count() == 0) break;
			vehicles.Valuate(AIBase.RandItem);
			local vehicle = vehicles.Begin();
			if (AIVehicle.GetVehicleType(vehicle) == AIVehicle.VT_ROAD) {
				AIVehicle.ReverseVehicle(vehicle);
			} else {
				AIOrder.SkipToOrder(vehicle, AIBase.RandRange(2));
			}
			break;
	}
}

function SyncBot::Start() {
	local cargoes = AICargoList();
	cargoes.Valuate(AICargo.HasCargoClass, AICargo.CC_PASSENGERS);
	cargoes.KeepValue(1);
	this.passengers = cargoes.Begin();
	AICompany.SetLoanAmount(AICompany.GetMaxLoanAmount());
	AIRoad.SetCurrentRoadType(AIRoad.ROADTYPE_ROAD);
	AIRail.SetCurrentRailType(AIRailTypeList().Begin());

	local next_report = 0;
	local lines = 0;
	while (true) {
		if (lines < ROAD_LINES + RAIL_LINES) {
			if (lines % 2 == 0 && lines / 2 < RAIL_LINES) {
				this.BuildRailLine();
			} else {
				this.BuildRoadLine();
			}
			lines++;
		}
		for (local i = 0; i < 8; i++) {
			this.Stir();
			this.Sleep(5);
		}
		if (this.GetTick() >= next_report) {
			local road = AIVehicleList();
			road.Valuate(AIVehicle.GetVehicleType);
			road.KeepValue(AIVehicle.VT_ROAD);
			AILog.Info("SYNCBOT buses=" + road.Count() + " trains=" + this.rails);
			next_report = this.GetTick() + 150;
		}
	}
}
