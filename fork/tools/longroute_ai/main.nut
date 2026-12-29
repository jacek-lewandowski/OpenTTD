/* The scripted company of fork/tools/longroute.py. On the ground that script makes (flat, with a sea across
 * the south) it builds one line for a train and one for a road vehicle, each with two long legs, and sends a
 * ship from the west coast to the east coast. It reports in lines that start with LONGROUTE. */

/* Where the lines and docks go. COAST_WEST and COAST_EAST are the coast tiles of the sea that SEA_X of
 * longroute.py describes; the rest has to stay north of its SEA_Y, except the docks. */
const WEST = 100;       /* x of the near ends of the lines */
const EAST = 6100;      /* x of the corners */
const RAIL_Y = 100;     /* y of the first rail leg */
const RAIL_END = 2100;
const ROAD_Y = 3000;
const ROAD_END = 4900;
const COAST_WEST = 31;  /* x of the coast tiles of the sea */
const COAST_EAST = 8160;
const DOCK_WEST_Y = 5100;
const DOCK_EAST_Y = 5900;

/* A side line leaves the route this often, so that the searches have junctions to pass. */
const SIDE_EVERY = 64;
const SIDE_LENGTH = 16;

class LongRoute extends AIController {
	watched = null; /* of tables: name, vehicle, target, far, from, done */

	function Start();
}

function LongRoute::Tile(x, y) {
	return AIMap.GetTileIndex(x, y);
}

function LongRoute::Check(ok, what) {
	if (!ok) AILog.Error("LONGROUTE FAILED to build " + what + ": " + AIError.GetLastErrorString());
}

/* The fastest engine of a list. */
function LongRoute::Fastest(list) {
	list.Valuate(AIEngine.IsBuildable);
	list.KeepValue(1);
	list.Valuate(AIEngine.GetMaxSpeed);
	list.Sort(AIList.SORT_BY_VALUE, false);
	return list.Begin();
}

/* A side line from the tile of a straight rail that runs along `ahead`. */
function LongRoute::RailSide(tile, ahead, side) {
	this.Check(AIRail.BuildRail(tile - ahead, tile, tile + side), "a rail junction");
	this.Check(AIRail.BuildRail(tile, tile + side, tile + side * (SIDE_LENGTH + 1)), "a rail side line");
}

function LongRoute::BuildRailLine(broken) {
	local list = AIEngineList(AIVehicle.VT_RAIL);
	list.Valuate(AIEngine.IsWagon);
	list.KeepValue(0);
	local engine = this.Fastest(list);
	AIRail.SetCurrentRailType(AIEngine.GetRailType(engine));
	local x = this.Tile(1, 0) - this.Tile(0, 0);
	local y = this.Tile(0, 1) - this.Tile(0, 0);

	local near = this.Tile(WEST, RAIL_Y);
	local corner = this.Tile(EAST, RAIL_Y);
	local far = this.Tile(EAST, RAIL_END);
	local depot = near - x;
	this.Check(AIRail.BuildRailDepot(depot, near), "the rail depot");
	this.Check(AIRail.BuildRailStation(near, AIRail.RAILTRACK_NE_SW, 1, 3, AIStation.STATION_NEW), "the near station");
	this.Check(AIRail.BuildRailStation(far - y * 2, AIRail.RAILTRACK_NW_SE, 1, 3, AIStation.STATION_NEW), "the far station");
	this.Check(AIRail.BuildRail(near + x * 2, near + x * 3, corner), "the first rail leg");
	this.Check(AIRail.BuildRail(corner - x, corner, corner + y), "the rail corner");
	this.Check(AIRail.BuildRail(corner, corner + y, far - y * 2), "the second rail leg");
	for (local at = WEST + SIDE_EVERY; at < EAST - SIDE_EVERY; at += SIDE_EVERY) this.RailSide(this.Tile(at, RAIL_Y), x, y);
	for (local at = RAIL_Y + SIDE_EVERY; at < RAIL_END - SIDE_EVERY; at += SIDE_EVERY) this.RailSide(this.Tile(EAST, at), y, x * -1);
	if (broken) this.Check(AITile.DemolishTile(this.Tile((WEST + EAST) / 2 + 7, RAIL_Y)), "the cut in the rail");

	local train = AIVehicle.BuildVehicle(depot, engine);
	this.Check(AIVehicle.IsValidVehicle(train), "the train");
	this.Send("train", train, far, near, (EAST - WEST) + (RAIL_END - RAIL_Y));
}

function LongRoute::BuildRoadLine(broken) {
	AIRoad.SetCurrentRoadType(AIRoad.ROADTYPE_ROAD);
	local passengers = AICargoList();
	passengers.Valuate(AICargo.HasCargoClass, AICargo.CC_PASSENGERS);
	passengers.KeepValue(1);
	local list = AIEngineList(AIVehicle.VT_ROAD);
	list.Valuate(AIEngine.GetRoadType);
	list.KeepValue(AIRoad.ROADTYPE_ROAD);
	list.Valuate(AIEngine.CanRefitCargo, passengers.Begin());
	list.KeepValue(1);
	local engine = this.Fastest(list);
	local x = this.Tile(1, 0) - this.Tile(0, 0);
	local y = this.Tile(0, 1) - this.Tile(0, 0);

	local near = this.Tile(WEST, ROAD_Y);
	local corner = this.Tile(EAST, ROAD_Y);
	local far = this.Tile(EAST, ROAD_END);
	local depot = near + x + y;
	this.Check(AIRoad.BuildRoadStation(near, near + x, AIRoad.ROADVEHTYPE_BUS, AIStation.STATION_NEW), "the near stop");
	this.Check(AIRoad.BuildRoadStation(far, far - y, AIRoad.ROADVEHTYPE_BUS, AIStation.STATION_NEW), "the far stop");
	this.Check(AIRoad.BuildRoadDepot(depot, near + x), "the road depot");
	this.Check(AIRoad.BuildRoad(near + x, near), "the road to the near stop");
	this.Check(AIRoad.BuildRoad(near + x, depot), "the road to the depot");
	this.Check(AIRoad.BuildRoad(near + x, corner), "the first road leg");
	this.Check(AIRoad.BuildRoad(corner, far - y), "the second road leg");
	this.Check(AIRoad.BuildRoad(far - y, far), "the road to the far stop");
	for (local at = WEST + SIDE_EVERY; at < EAST - SIDE_EVERY; at += SIDE_EVERY) {
		this.Check(AIRoad.BuildRoad(this.Tile(at, ROAD_Y), this.Tile(at, ROAD_Y + SIDE_LENGTH)), "a side road");
	}
	for (local at = ROAD_Y + SIDE_EVERY; at < ROAD_END - SIDE_EVERY; at += SIDE_EVERY) {
		this.Check(AIRoad.BuildRoad(this.Tile(EAST, at), this.Tile(EAST - SIDE_LENGTH, at)), "a side road");
	}
	if (broken) this.Check(AITile.DemolishTile(this.Tile((WEST + EAST) / 2 + 7, ROAD_Y)), "the cut in the road");

	local bus = AIVehicle.BuildVehicle(depot, engine);
	this.Check(AIVehicle.IsValidVehicle(bus), "the road vehicle");
	this.Send("road", bus, far, near, (EAST - WEST) + (ROAD_END - ROAD_Y));
}

function LongRoute::BuildSeaLine() {
	local engine = this.Fastest(AIEngineList(AIVehicle.VT_WATER));
	local x = this.Tile(1, 0) - this.Tile(0, 0);
	local west = this.Tile(COAST_WEST, DOCK_WEST_Y);
	local east = this.Tile(COAST_EAST, DOCK_EAST_Y);
	local depot = this.Tile(COAST_WEST + 8, DOCK_WEST_Y + 4);
	this.Check(AIMarine.BuildDock(west, AIStation.STATION_NEW), "the west dock");
	this.Check(AIMarine.BuildDock(east, AIStation.STATION_NEW), "the east dock");
	this.Check(AIMarine.BuildWaterDepot(depot, depot + x), "the ship depot");

	local ship = AIVehicle.BuildVehicle(depot, engine);
	this.Check(AIVehicle.IsValidVehicle(ship), "the ship");
	this.Send("ship", ship, east, west, AIMap.DistanceManhattan(depot, east));
}

function LongRoute::Send(name, vehicle, far, near, length) {
	AIOrder.AppendOrder(vehicle, far, AIOrder.OF_NONE);
	AIOrder.AppendOrder(vehicle, near, AIOrder.OF_NONE);
	this.Check(AIVehicle.StartStopVehicle(vehicle), "the start of the " + name);
	this.watched.append({name = name, vehicle = vehicle, far = far, length = length, done = false});
	AILog.Info("LONGROUTE " + name + " sent, " + AIEngine.GetName(AIVehicle.GetEngineType(vehicle)) + " at most " +
			AIEngine.GetMaxSpeed(AIVehicle.GetEngineType(vehicle)) + ", route of " + length + " tiles");
}

function LongRoute::Events() {
	while (AIEventController.IsEventWaiting()) {
		local event = AIEventController.GetNextEvent();
		if (event.GetEventType() != AIEvent.ET_VEHICLE_LOST) continue;
		local lost = AIEventVehicleLost.Convert(event).GetVehicleID();
		foreach (item in this.watched) {
			if (item.vehicle == lost) AILog.Warning("LONGROUTE LOST " + item.name + " on " + this.Date());
		}
	}
}

function LongRoute::Date() {
	local date = AIDate.GetCurrentDate();
	return AIDate.GetYear(date) + "-" + AIDate.GetMonth(date) + "-" + AIDate.GetDayOfMonth(date);
}

/* The train and the road vehicle are done when they reach their far station and turn to the next order, the
 * ship when half of the way to the east dock lies behind it. */
function LongRoute::Watch(report) {
	local left = 0;
	local line = "";
	foreach (item in this.watched) {
		local distance = AIMap.DistanceManhattan(AIVehicle.GetLocation(item.vehicle), item.far);
		line += " " + item.name + "=" + distance;
		if (!item.done) {
			if (item.name == "ship") {
				item.done = distance <= item.length / 2;
			} else {
				item.done = AIOrder.ResolveOrderPosition(item.vehicle, AIOrder.ORDER_CURRENT) == 1 && distance <= 16;
			}
			if (item.done) AILog.Info("LONGROUTE ARRIVED " + item.name + " on " + this.Date() + ", " + distance + " tiles from its target");
		}
		if (!item.done) left++;
	}
	if (report) AILog.Info("LONGROUTE " + this.Date() + " tiles to go:" + line);
	return left;
}

function LongRoute::Start() {
	local broken = this.GetSetting("broken") == 1;
	this.watched = [];
	AICompany.SetLoanAmount(AICompany.GetMaxLoanAmount());
	this.BuildRailLine(broken);
	this.BuildRoadLine(broken);
	this.BuildSeaLine();
	AILog.Info("LONGROUTE built");

	local next_report = 0;
	while (true) {
		this.Events();
		local report = this.GetTick() >= next_report;
		if (report) next_report = this.GetTick() + 2000;
		if (this.Watch(report) == 0) break;
		this.Sleep(10);
	}
	AILog.Info("LONGROUTE DONE on " + this.Date());
	while (true) {
		this.Events();
		this.Sleep(100);
	}
}
