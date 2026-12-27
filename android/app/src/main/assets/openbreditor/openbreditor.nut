// OpenBreditor, the side of the game. The page (openbreditor.js) sends requests, this answers them.
//
// Nothing here knows a mod: skills, items, looks and values are found in the running game. As a mod can change
// anything, each request is tried on its own, and each edit of a brother is checked against what the save can hold
// and taken back when the game does not accept it.
::OpenBreditor <- {
	Handle = null,
	Undo = [],
	Place = null, // the stash that `Undo` is about: another campaign has another
	After = null, // what was in it after the last edit
	Touched = [], // items of the stash that the running edit took, with their values
	Trusted = {}, // brothers that could be built again from what a save has of them
	Broken = null, // the stash of a campaign in which an edit could not be taken back
	Kept = {},
	Ops = {},
	Object = {}
};

// ---- What a save would contain ----

// Writes to a list in place of a file, and notes numbers that a file could not hold.
::OpenBreditor.recorder <- function()
{
	local list = [], bad = [];
	local out = { List = list, Bad = bad };
	local whole = function( _min, _max )
	{
		return function( _v )
		{
			if (typeof _v == "bool") _v = _v ? 1 : 0;
			if (typeof _v != "integer" && typeof _v != "float") throw "a value is no number";
			if (_v < _min || (_max != null && _v > _max)) bad.push(_v);
			list.push(_v);
		};
	};
	out.writeU8 <- whole(0, 255);
	out.writeI8 <- whole(-128, 127);
	out.writeU16 <- whole(0, 65535);
	out.writeI16 <- whole(-32768, 32767);
	out.writeU32 <- whole(-2147483647, null);
	out.writeI32 <- whole(-2147483647, null);
	out.writeF32 <- function( _v ) { if (typeof _v != "integer" && typeof _v != "float") throw "a value is no number"; list.push(_v); };
	out.writeBool <- function( _v ) { if (typeof _v != "bool") throw "a value is no yes or no"; list.push(_v); };
	out.writeString <- function( _v )
	{
		if (typeof _v != "string") throw "a value is no text";
		if (_v.len() > 60000) bad.push(_v.len());
		list.push(_v);
	};
	out.getMetaData <- function() { return ::OpenBreditor.metaData(); };
	return out;
};

// Reads such a list again, like the game reads a save.
::OpenBreditor.player <- function( _list )
{
	local at = 0;
	local next = function( ... )
	{
		if (at >= _list.len()) throw "read more than was written";
		return _list[at++];
	};
	local read = { atEnd = function() { return at == _list.len(); } };
	foreach( kind in ["Bool", "U8", "I8", "U16", "I16", "U32", "I32", "F32", "String"] ) read["read" + kind] <- next;
	read.getMetaData <- function() { return ::OpenBreditor.metaData(); };
	return read;
};

// Mods ask with which of their versions a save was made. It is the running one.
::OpenBreditor.metaData <- function()
{
	return {
		function getVersion() { return ::Const.Serialization.Version; }
		function getName() { return ""; }
		function getFileName() { return ""; }
		function getString( _key )
		{
			local id = _key;
			if (id.len() > 7 && id.slice(id.len() - 7) == "Version") id = id.slice(0, id.len() - 7);
			try { if (::Hooks.hasMod(id)) return ::Hooks.getMod(id).getVersionString(); } catch( e ) {}
			try { return ::MSU.System.Registry.getModByID(id).getVersionString(); } catch( e ) {}
			try { return "" + ::mods_getRegisteredMod(id).Version; } catch( e ) {}
			return "";
		}
		function getInt( _key ) { return 0; }
		function getFloat( _key ) { return 0.0; }
		function hasData( _key ) { return this.getString(_key) != ""; }
		function setString( _key, _value ) {}
		function setInt( _key, _value ) {}
		function setFloat( _key, _value ) {}
	};
};

::OpenBreditor.record <- function( _object )
{
	local out = this.recorder();
	_object.onSerialize(out);
	return out;
};

// The game itself saves the pictures that a brother consists of, so `onSerialize` does not have them. Which there are
// is seen by letting a new one, who is thrown away, set himself up once more: mods add their own.
::OpenBreditor.Pictures <- null;

::OpenBreditor.pictures <- function()
{
	if (this.Pictures != null) return this.Pictures;
	local names = [], roster = ::World.getPlayerRoster(), changed = [], whole = false;
	local b = roster.create("scripts/entity/tactical/player");
	try
	{
		local note = function( _name, ... ) { if (names.find(_name) == null) names.push(_name); return b.getSprite(_name); };
		for( local t = b; t != null; t = t.getdelegate() )
		{
			foreach( key in ["addSprite", "insertSprite"] )
			{
				changed.push([t, key, t.rawin(key) ? t.rawget(key) : null]);
				t.rawset(key, note);
			}
		}
		b.onInit();
		whole = true;
	}
	catch( e ) { ::logWarning("OpenBreditor, the list of pictures: " + e); }
	foreach( c in changed ) { if (c[2] == null) c[0].rawdelete(c[1]); else c[0].rawset(c[1], c[2]); }
	roster.remove(b);
	foreach( n in ["body", "head", "hair", "beard", "beard_top", "tattoo_head", "tattoo_body", "scar_head", "scar_body", "injury", "injury_body", "eye_rings", "closed_eyes"] ) if (names.find(n) == null) names.push(n);
	if (whole) this.Pictures = names; // else the next one may work
	return names;
};

::OpenBreditor.PictureValues <- ["Visible", "Alpha", "Scale", "Saturation", "Rotation"];

::OpenBreditor.takeLooks <- function( _bro )
{
	local r = {};
	foreach( n in this.pictures() )
	{
		if (!_bro.hasSprite(n)) continue;
		local s = _bro.getSprite(n), look = { Brush = this.brushOf(_bro, n) };
		foreach( v in this.PictureValues ) try { look[v] <- s[v]; } catch( e ) {}
		try { look.Color <- ::format("#%02x%02x%02x%02x", this.part255(s.Color.A), this.part255(s.Color.R), this.part255(s.Color.G), this.part255(s.Color.B)); } catch( e ) {}
		r[n] <- look;
	}
	return r;
};

::OpenBreditor.part255 <- function( _v ) { return typeof _v == "float" ? (_v * 255.0 + 0.5).tointeger() : _v; };

::OpenBreditor.putLooks <- function( _bro, _looks )
{
	foreach( n, look in _looks )
	{
		if (!_bro.hasSprite(n)) continue;
		local s = _bro.getSprite(n);
		if (look.Brush != "" && ::doesBrushExist(look.Brush)) s.setBrush(look.Brush); else s.resetBrush();
		foreach( v in this.PictureValues ) if (v in look) try { s[v] = look[v]; } catch( e ) {}
		if ("Color" in look) try { s.Color = ::createColor(look.Color); } catch( e ) {}
	}
	_bro.getItems().updateAppearance();
};

// All of a brother, to build him again.
::OpenBreditor.snapshot <- function( _bro ) { return { List = this.record(_bro).List, Looks = this.takeLooks(_bro) }; };

// Whether two lists have the same content. Skills of equal rank may change places whenever the game sorts them.
::OpenBreditor.same <- function( _a, _b )
{
	if (_a.len() != _b.len()) return false;
	local count = {};
	foreach( i, v in _a )
	{
		if (typeof _b[i] == typeof v && _b[i] == v) continue; // 1 and 1.0 are equal, but not as keys
		count[v] <- (v in count ? count[v] : 0) + 1;
		count[_b[i]] <- (_b[i] in count ? count[_b[i]] : 0) - 1;
	}
	foreach( n in count ) if (n != 0) return false;
	return true;
};

// ---- Brothers and the stash ----

::OpenBreditor.bro <- function( _id )
{
	foreach( b in ::World.getPlayerRoster().getAll() ) if (b.getID() == _id) return b;
	throw "This one is not in the company any more.";
};

::OpenBreditor.stash <- function() { return ::World.Assets.getStash(); };

// Tries one after the other: mods and versions of the game name things differently. Null if none works.
::OpenBreditor.first <- function( _tries, _else = null )
{
	foreach( f in _tries ) { try { local v = f(); if (v != null) return v; } catch( e ) {} }
	return _else;
};

::OpenBreditor.refresh <- function( _bro )
{
	_bro.getSkills().update();
	try { if (_bro.getHitpoints() > _bro.getHitpointsMax()) _bro.setHitpoints(_bro.getHitpointsMax()); } catch( e ) {}
	try { _bro.setDirty(true); } catch( e ) {}
};

// A brother as in a snapshot, in the place of `_old`, or as a new one.
::OpenBreditor.build <- function( _shot, _old = null )
{
	local roster = ::World.getPlayerRoster();
	local place = _old == null ? null : _old.getPlaceInFormation();
	local b = roster.create("scripts/entity/tactical/player");
	try
	{
		local read = this.player(_shot.List);
		b.onDeserialize(read);
		if (!read.atEnd()) throw "not all of the brother was read";
		this.putLooks(b, _shot.Looks);
		this.relink(b, _old == null ? [b] : roster.getAll());
		if (place != null) b.setPlaceInFormation(place);
		this.refresh(b);
	}
	catch( e )
	{
		roster.remove(b);
		throw e;
	}
	if (_old != null)
	{
		// What came from the stash goes back there, and must not count as worn.
		foreach( item in _old.getItems().getAllItems() ) try { this.takeOff(_old, item); } catch( e ) {}
		local id = _old.getID();
		roster.remove(_old);
		foreach( s in this.Undo ) if (s.ID == id) s.ID = b.getID(); // the older steps are about the same man
		this.Trusted[b.getID()] <- 1;
	}
	return b;
};

// Legends remembers what everyone wears in each formation by the items' numbers, and new items have new ones.
::OpenBreditor.relink <- function( _bro, _men )
{
	local now = {};
	foreach( item in _bro.getItems().getAllItems() ) try { now[item.m.OldID] <- item.getInstanceID(); } catch( e ) {}
	if (now.len() == 0) return;
	foreach( man in _men )
	{
		try
		{
			local worn = man.m.Formations.m;
			foreach( lists in [worn.Items, worn.Bags] )
			{
				foreach( list in lists ) foreach( i, id in list ) if (id in now) list[i] = now[id];
			}
		}
		catch( e ) {}
	}
};

// Throws if a save with this brother could not be loaded again.
::OpenBreditor.tryBrother <- function( _shot )
{
	::World.getPlayerRoster().remove(this.build(_shot));
};

// The same for a new item.
::OpenBreditor.tryItem <- function( _item )
{
	local out = this.record(_item);
	if (out.Bad.len() != 0) throw "The save cannot hold this item.";
	local read = this.player(out.List);
	::new(this.scriptOf(_item)).onDeserialize(read);
	if (!read.atEnd()) throw "The save cannot hold this item.";
	return _item;
};

::OpenBreditor.step <- function( _what, _bro = null )
{
	this.usable();
	this.Touched = [];
	return { What = _what, ID = _bro == null ? null : _bro.getID(), Bro = _bro == null ? null : this.snapshot(_bro), Stash = clone this.stash().m.Items, Items = this.Touched };
};

// Forgets the steps when the stash is not as the last edit left it: the player went on playing or loaded a save, and
// an older stash would take away what he found since.
::OpenBreditor.usable <- function()
{
	local stash = this.stash();
	if (this.Broken != null && this.Broken == stash) throw "An edit could not be taken back. Load your save again, and do not save this one.";
	this.Broken = null;
	local same = this.Place == stash && this.After != null && this.After.len() == stash.m.Items.len();
	if (same) foreach( i, item in stash.m.Items ) if (this.After[i] != item) { same = false; break; }
	if (!same) { this.Undo.clear(); this.Trusted = {}; }
	this.mark();
};

::OpenBreditor.mark <- function()
{
	this.Place = this.stash();
	this.After = clone this.Place.m.Items;
};

::OpenBreditor.push <- function( _step )
{
	this.Undo.push(_step);
	if (this.Undo.len() > 15) this.Undo.remove(0);
	this.mark();
};

::OpenBreditor.takeBack <- function( _step )
{
	local b = null;
	try
	{
		if (_step.Bro != null) b = this.build(_step.Bro, this.bro(_step.ID));
	}
	catch( e )
	{
		this.Broken = this.stash();
		throw "It could not be taken back (" + e + "). Load your save again, and do not save this one.";
	}
	foreach( t in _step.Items ) foreach( k, v in t.Values ) try { t.Item.m[k] = v; } catch( e ) {}
	this.stash().m.Items = clone _step.Stash;
	try { this.stash().resize(_step.Stash.len()); } catch( e ) {}
	this.mark();
	return b == null ? null : b.getID();
};

// Every edit of a brother goes through here. Returns the brother's id, which is another one after a taken back edit.
// `_deep` is for edits that bring in something new, which the game must also be able to read from a save.
::OpenBreditor.edit <- function( _bro, _what, _do, _deep = false )
{
	local before = this.recorder();
	_bro.onSerialize(before);
	local step = this.step(_what, _bro);
	if (!(_bro.getID() in this.Trusted))
	{
		try { this.tryBrother(step.Bro); }
		catch( e ) { throw "This one cannot be edited safely with your mods (" + e + "). Nothing was changed."; }
		this.Trusted[_bro.getID()] <- 1;
	}
	local problem = null;
	try
	{
		_do();
		this.refresh(_bro);
		if (this.worse(before.Bad, this.record(_bro).Bad)) problem = "That number does not fit into a save.";
		else if (_deep) this.tryBrother(this.snapshot(_bro));
	}
	catch( e ) { problem = "" + e; }
	if (problem == null) { this.push(step); return _bro.getID(); }

	local id = null;
	try { id = this.takeBack(step); }
	catch( e ) { throw problem + " " + e; }
	throw { Text = problem + " Nothing was changed.", ID = id };
};

// Whether there is a number that does not fit among `_after` that was not there before.
::OpenBreditor.worse <- function( _before, _after )
{
	local left = clone _before;
	foreach( v in _after )
	{
		local i = left.find(v);
		if (i == null) return true;
		left.remove(i);
	}
	return false;
};

::OpenBreditor.scriptOf <- function( _object ) { return ::IO.scriptFilenameByHash(_object.ClassNameHash); };

::OpenBreditor.brief <- function( _b )
{
	local r = { id = _b.getID(), name = _b.getNameOnly(), title = _b.getTitle(), level = _b.getLevel(), image = _b.getImagePath(), x = 0, y = 0, icon = "", place = 255 };
	try { r.x = _b.getImageOffsetX(); r.y = _b.getImageOffsetY(); } catch( e ) {}
	try { r.icon = _b.getBackground().getIconColored(); } catch( e ) {}
	try { r.place = _b.getPlaceInFormation(); } catch( e ) {}
	return r;
};

// ---- Items ----

::OpenBreditor.itemInfo <- function( _item )
{
	local r = { id = _item.getInstanceID(), name = _item.getName(), icon = _item.getIcon(), slot = _item.getSlotType(), over = [], amount = "", named = false, value = 0 };
	try
	{
		local over = _item.getIconOverlay();
		if (typeof over == "string") over = [over];
		foreach( o in over ) if (typeof o == "string" && o != "") r.over.push(o);
	}
	catch( e ) {}
	try { if (_item.isAmountShown()) r.amount = "" + _item.getAmountString(); } catch( e ) {}
	try { r.named = _item.isItemType(::Const.Items.ItemType.Named) || _item.isItemType(::Const.Items.ItemType.Legendary); } catch( e ) {}
	try { r.value = _item.m.Value; } catch( e ) {}
	try { if (_item.m.IconLarge != "") r.large <- _item.m.IconLarge; } catch( e ) {}
	try { r.condition <- _item.getCondition(); r.conditionMax <- _item.getConditionMax(); } catch( e ) {}
	return r;
};

::OpenBreditor.canBag <- function( _item, _bro )
{
	return this.first([
		function() { return _item.isAllowedInBag(_bro); },
		function() { return _item.isAllowedInBag(); },
		function() { return _item.m.IsAllowedInBag; }
	], false);
};

// An item of the stash, of a brother, or a new one, wherever the page found it.
::OpenBreditor.takeItem <- function( _r )
{
	if ("script" in _r && _r.script != null) return this.tryItem(::new(_r.script));
	foreach( i, item in this.stash().m.Items )
	{
		if (item != null && item.getInstanceID() == _r.item)
		{
			this.Touched.push({ Item = item, Values = this.plain(item.m) });
			this.stash().m.Items[i] = null;
			return item;
		}
	}
	throw "This item is not in the stash any more.";
};

::OpenBreditor.toStash <- function( _item )
{
	local stash = this.stash();
	if (stash.getNumberOfEmptySlots() == 0)
	{
		if (stash.m.Items.len() >= 1000) throw "The stash is full.";
		stash.resize(stash.m.Items.len() + 9);
	}
	if (stash.add(_item) == null) throw "The stash does not take this item.";
};

::OpenBreditor.itemOf <- function( _bro, _instance )
{
	foreach( item in _bro.getItems().getAllItems() ) if (item.getInstanceID() == _instance) return item;
	throw "This item is gone.";
};

::OpenBreditor.takeOff <- function( _bro, _item )
{
	local items = _bro.getItems();
	local gone = _item.getCurrentSlotType() == ::Const.ItemSlot.Bag ? items.removeFromBag(_item) : items.unequip(_item);
	if (gone == false) throw "The game does not let this item be taken off.";
};

::OpenBreditor.wear <- function( _bro, _item, _slot )
{
	local items = _bro.getItems();
	if (_slot == ::Const.ItemSlot.Bag)
	{
		if (!this.canBag(_item, _bro)) throw "This does not go into a bag.";
		if (!items.hasEmptySlot(_slot)) throw "The bags are full.";
		if (items.addToBag(_item) == false) throw "The game does not let this be carried.";
		return;
	}
	local slot = _item.getSlotType();
	if (slot == null || slot == ::Const.ItemSlot.None) throw "This cannot be worn. Add it to the stash instead.";
	local old = [items.getItemAtSlot(slot)];
	local blocked = this.first([function() { return _item.getBlockedSlotType(); }]);
	if (blocked != null) old.push(items.getItemAtSlot(blocked));
	if (items.hasBlockedSlot(slot)) old.push(items.getItemAtSlot(::Const.ItemSlot.Mainhand));
	foreach( o in old )
	{
		if (o == null || o == -1) continue;
		this.takeOff(_bro, o);
		this.toStash(o);
	}
	if (items.equip(_item) == false) throw "The game does not let this be worn.";
};

// ---- Values that the save keeps, found by trying ----

// The plain values of a script object with the tables it inherits from.
::OpenBreditor.plain <- function( _table )
{
	local all = {};
	for( local t = _table, depth = 0; t != null && depth < 12; t = t.getdelegate(), ++depth )
	{
		foreach( k, v in t )
		{
			local kind = typeof v;
			if (typeof k == "string" && !(k in all) && (kind == "integer" || kind == "float" || kind == "bool" || kind == "string")) all[k] <- v;
		}
	}
	return all;
};

// Which of `_table`'s values change what `_owner` writes into a save.
::OpenBreditor.kept <- function( _key, _table, _owner )
{
	if (_key in this.Kept) return this.Kept[_key];
	local names = [], first = this.record(_owner).List;
	foreach( k, v in this.plain(_table) )
	{
		local other = typeof v == "bool" ? !v : typeof v == "string" ? v + "x" : v == 1 ? 2 : 1;
		local differs = false;
		try { _table[k] = other; differs = !this.same(first, this.record(_owner).List); } catch( e ) {}
		_table[k] = v;
		if (!differs) continue;
		// A mod's script may do more with a value than write it. Such a one is not offered, the others are.
		local now = this.record(_owner).List;
		if (this.same(first, now)) names.push(k);
		else first = now;
	}
	names.sort();
	this.Kept[_key] <- names;
	return names;
};

::OpenBreditor.values <- function( _key, _table, _owner, _without = [] )
{
	local r = [];
	foreach( k in this.kept(_key, _table, _owner) )
	{
		if (_without.find(k) == null) r.push({ key = k, value = _table[k], kind = typeof _table[k] });
	}
	return r;
};

::OpenBreditor.setValue <- function( _table, _key, _value )
{
	if (!(_key in this.plain(_table))) throw "There is no such value.";
	switch( typeof _table[_key] )
	{
	case "integer": _value = _value.tointeger(); break;
	case "float": _value = _value.tofloat(); break;
	case "bool": _value = _value ? true : false; break;
	default: _value = "" + _value;
	}
	_table[_key] = _value;
};

// ---- Skills ----

::OpenBreditor.kindOf <- function( _skill )
{
	local T = ::Const.SkillType;
	if (_skill.isType(T.Background)) return "background";
	if (_skill.isType(T.PermanentInjury)) return "permanent";
	if (_skill.isType(T.TemporaryInjury) || ("SemiInjury" in T && _skill.isType(T.SemiInjury))) return "injury";
	if (_skill.isType(T.Perk)) return "perk";
	if (_skill.isType(T.Trait)) return "trait";
	if (_skill.isType(T.DrugEffect)) return "effect";
	return null;
};

// `in` does not see the values that a script inherits, reading does.
::OpenBreditor.field <- function( _object, _key, _default = null )
{
	try { return _object.m[_key]; } catch( e ) { return _default; }
};

::OpenBreditor.skillInfo <- function( _skill )
{
	local r = { id = _skill.getID(), name = _skill.getName(), icon = "", text = "" };
	r.icon = this.first([function() { return _skill.getIconColored(); }, function() { return _skill.getIcon(); }], "");
	r.text = this.first([function() { return _skill.getDescription(); }], "");
	if (r.name.find("Background: ") == 0) r.name = r.name.slice(12);
	if (r.text == "") r.text = this.field(_skill, "BackgroundDescription", "");
	return r;
};

// How good a trait is and what it is about, for sorting. The game has no list of that, but its descriptions show good
// numbers in one colour and bad ones in another, each with the icon of an attribute.
::OpenBreditor.Subjects <- {
	health = "Hitpoints", fatigue = "Fatigue", bravery = "Resolve", morale = "Resolve", initiative = "Initiative", melee_skill = "Melee Skill", hitchance = "Melee Skill",
	ranged_skill = "Ranged Skill", melee_defense = "Melee Defense", ranged_defense = "Ranged Defense", action_points = "Action Points", vision = "Vision",
	damage_dealt = "Damage", regular_damage = "Damage", armor_damage = "Damage", direct_damage = "Damage", chance_to_hit_head = "Damage", damage_received = "Protection",
	armor_body = "Protection", armor_head = "Protection", sturdiness = "Protection", xp_received = "Experience", asset_money = "Money", asset_daily_money = "Money", asset_food = "Food"
};

::OpenBreditor.rate <- function( _skill, _kind )
{
	local r = { rank = 3, tier = "Special", group = "Other" };
	if (_kind == "background")
	{
		local E = this, has = function( _key ) { return E.field(_skill, _key) == true; };
		local cost = this.field(_skill, "DailyCost", 0);
		r.rank = cost >= 15 ? 0 : cost >= 7 ? 1 : 2;
		r.tier = ["Costly", "Usual", "Cheap"][r.rank];
		r.group = has("IsCombatBackground") ? "Fighters" : has("IsNoble") ? "Nobles" : has("IsLowborn") ? "Lowborn" : "Other";
		return r;
	}
	local good = 0, bad = 0;
	foreach( line in _skill.getTooltip() )
	{
		if (!("text" in line) || typeof line.text != "string" || !("icon" in line) || typeof line.icon != "string") continue;
		if (line.text.find(::Const.UI.Color.PositiveValue) != null) ++good;
		if (line.text.find(::Const.UI.Color.NegativeValue) != null) ++bad;
		if (r.group != "Other") continue;
		foreach( icon, subject in this.Subjects ) if (line.icon.find("/" + icon + ".png") != null) r.group = subject;
	}
	if (good + bad != 0)
	{
		r.rank = bad == 0 ? 0 : good == 0 ? 2 : 1;
		r.tier = ["Good", "Mixed", "Bad"][r.rank];
	}
	return r;
};

// Whether a wound is a light one: the game deals it with less damage.
::OpenBreditor.severity <- function( _script )
{
	foreach( list in ::Const.Injury )
	{
		if (typeof list != "array") continue;
		foreach( i in list ) if (typeof i == "table" && "Script" in i && "Threshold" in i && _script == "scripts/skills/" + i.Script) return i.Threshold <= 0.25 ? "Light" : "Heavy";
	}
	return null;
};

::OpenBreditor.addRating <- function( _info, _skill, _kind, _script )
{
	local rate = { rank = 3, tier = "Other", group = "Other" };
	try { rate = this.rate(_skill, _kind); } catch( e ) {}
	if (_kind == "injury")
	{
		local s = this.first([function() { return ::OpenBreditor.severity(_script); }]);
		if (s != null) { rate.tier = s; rate.rank = s == "Light" ? 1 : 2; }
	}
	_info.rank <- rate.rank;
	_info.tier <- rate.tier;
	_info.group <- rate.group;
};

// The tier and the group of each perk, from whichever kind of perk groups there is.
::OpenBreditor.perkPlaces <- function()
{
	local places = {};
	local put = function( _id, _tier, _group ) { if (!(_id in places)) places[_id] <- { tier = _tier, group = _group }; };
	try
	{
		foreach( p in ::Const.Perks.LookupMap ) foreach( id in p.PerkGroupIDs )
		{
			local g = ::DynamicPerks.PerkGroups.findById(id);
			foreach( i, row in g.getTree() ) if (row.find(p.ID) != null) put(p.ID, i + 1, g.getName());
		}
	}
	catch( e ) {}
	foreach( g in ::Const.Perks )
	{
		try
		{
			if (typeof g != "table" || !("Tree" in g) || !("Name" in g)) continue;
			foreach( i, row in g.Tree ) foreach( p in row ) put(typeof p == "integer" ? ::Const.Perks.PerkDefObjects[p].ID : typeof p == "string" ? p : p.ID, i + 1, g.Name);
		}
		catch( e ) {}
	}
	try { foreach( i, row in ::Const.Perks.Perks ) foreach( p in row ) put(p.ID, i + 1, ""); } catch( e ) {}
	return places;
};

::OpenBreditor.perkDef <- function( _id )
{
	local def = this.first([
		function() { return ::Const.Perks.findById(_id); },
		function() { return ::Const.Perks.LookupMap[_id]; },
		function() { foreach( p in ::Const.Perks.PerkDefObjects ) if (p.ID == _id) return p; }
	]);
	if (def == null) throw "There is no such perk.";
	return def;
};

::OpenBreditor.perkRows <- function( _bro )
{
	local tries = [
		function() { return _bro.getPerkTree().getTree(); },
		function() { return _bro.getBackground().getPerkTree(); },
		function() { return _bro.getPerkTree(); },
		function() { return ::Const.Perks.Perks; }
	];
	foreach( f in tries )
	{
		try
		{
			local rows = [];
			foreach( row in f() )
			{
				local ids = [];
				foreach( p in row ) ids.push(typeof p == "string" ? p : p.ID);
				rows.push(ids);
			}
			if (rows.len() != 0) return rows;
		}
		catch( e ) {}
	}
	return [];
};

// ---- Looks ----

::OpenBreditor.Looks <- [
	{ Key = "body", Name = "Body", Lists = ["Bodies"], Sprites = ["body"] },
	{ Key = "head", Name = "Face", Lists = ["Faces"], Sprites = ["head"] },
	{ Key = "hair", Name = "Hair", Lists = ["Hair"], Sprites = ["hair"], Color = true, None = true },
	{ Key = "beard", Name = "Beard", Lists = ["Beards"], Sprites = ["beard"], Color = true, None = true },
	{ Key = "tattoo", Name = "Tattoos and scars", Lists = ["Tattoos"], Sprites = ["tattoo_head", "tattoo_body"], None = true }
];

// All names that the game or a mod has in a table of lists, such as the hair of each people.
::OpenBreditor.names <- function( _tables )
{
	local found = {}, r = [];
	foreach( t in _tables )
	{
		if (!(t in ::Const)) continue;
		foreach( list in ::Const[t] )
		{
			if (typeof list != "array") continue;
			foreach( n in list ) if (typeof n == "string" && n != "" && !(n in found)) { found[n] <- 1; r.push(n); }
		}
	}
	r.sort();
	return r;
};

::OpenBreditor.brushOf <- function( _bro, _sprite )
{
	if (!_bro.hasSprite(_sprite)) return "";
	local s = _bro.getSprite(_sprite);
	return s.HasBrush ? s.getBrush().Name : "";
};

::OpenBreditor.setBrush <- function( _bro, _sprite, _brush )
{
	if (!_bro.hasSprite(_sprite)) return;
	local s = _bro.getSprite(_sprite);
	if (_brush == "" || !::doesBrushExist(_brush)) s.resetBrush();
	else { s.setBrush(_brush); s.Visible = true; }
};

// "hair_grey_07" is the colour "grey" and the style "07".
::OpenBreditor.styleOf <- function( _brush, _prefix, _colors )
{
	local r = { color = "", style = "" };
	if (_brush.len() <= _prefix.len() + 1 || _brush.slice(0, _prefix.len() + 1) != _prefix + "_") return r;
	local rest = _brush.slice(_prefix.len() + 1);
	foreach( c in _colors )
	{
		if (rest.len() > c.len() + 1 && rest.slice(0, c.len() + 1) == c + "_" && c.len() > r.color.len()) { r.color = c; r.style = rest.slice(c.len() + 1); }
	}
	return r;
};

::OpenBreditor.setLook <- function( _bro, _key, _style, _color )
{
	switch( _key )
	{
	case "body":
		local tattoo = this.brushOf(_bro, "tattoo_body"), old = this.brushOf(_bro, "body");
		if (!::doesBrushExist(_style)) throw "This body has no picture.";
		this.setBrush(_bro, "body", _style);
		if (_bro.hasSprite("injury_body"))
		{
			local injury = _bro.getSprite("injury_body"), visible = injury.Visible;
			this.setBrush(_bro, "injury_body", _style + "_injured");
			injury.Visible = visible;
		}
		if (tattoo.len() > old.len() && tattoo.slice(tattoo.len() - old.len()) == old) this.setBrush(_bro, "tattoo_body", tattoo.slice(0, tattoo.len() - old.len()) + _style);
		break;
	case "head":
		if (!::doesBrushExist(_style)) throw "This face has no picture.";
		this.setBrush(_bro, "head", _style);
		break;
	case "tattoo":
		this.setBrush(_bro, "tattoo_head", _style == "" ? "" : _style + "_head");
		this.setBrush(_bro, "tattoo_body", _style == "" ? "" : _style + "_" + this.brushOf(_bro, "body"));
		break;
	default:
		local brush = _style == "" ? "" : _key + "_" + _color + "_" + _style;
		if (brush != "" && !::doesBrushExist(brush)) throw "This style has no picture in this colour.";
		this.setBrush(_bro, _key, brush);
		if (_key == "beard") this.setBrush(_bro, "beard_top", brush == "" ? "" : brush + "_top");
	}
};

// Shows him without a helmet while his looks are changed. `updateAppearance` puts it back.
::OpenBreditor.bare <- function( _bro, _on )
{
	_bro.getItems().updateAppearance();
	if (!_on) return;
	foreach( n in ["helmet", "helmet_damage", "helmet_vanity", "helmet_vanity_lower", "helmet_helm", "helmet_top", "helmet_vanity_2", "helmet_vanity_lower_2"] )
	{
		if (_bro.hasSprite(n)) _bro.getSprite(n).Visible = false;
	}
	foreach( n in ["hair", "beard", "beard_top", "tattoo_head", "head"] ) if (_bro.hasSprite(n)) _bro.getSprite(n).Visible = true;
	_bro.setDirty(true);
};

// ---- Requests ----

::OpenBreditor.Ops.state <- function( _r )
{
	local E = ::OpenBreditor, bros = [];
	try { E.usable(); } catch( e ) {}
	foreach( b in ::World.getPlayerRoster().getAll() ) { try { bros.push(E.brief(b)); } catch( e ) { ::logWarning("OpenBreditor, a brother: " + e); } }
	bros.sort(@( a, b ) a.place <=> b.place);
	return { slots = ::Const.ItemSlot, bros = bros, company = E.first([function() { return ::World.Assets.getName(); }], ""), undo = E.Undo.len() == 0 ? "" : E.Undo.top().What };
};

::OpenBreditor.Ops.stash <- function( _r )
{
	local E = ::OpenBreditor, r = [];
	foreach( item in E.stash().m.Items ) if (item != null) { try { r.push(E.itemInfo(item)); } catch( e ) {} }
	return { items = r, size = E.stash().m.Items.len() };
};

::OpenBreditor.Ops.bro <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), S = ::Const.ItemSlot, items = b.getItems();
	local r = { brief = E.brief(b), problems = [] };
	local part = function( _name, _f )
	{
		try { r[_name] <- _f(); }
		catch( e ) { r.problems.push(_name + ": " + e); ::logWarning("OpenBreditor, " + _name + ": " + e); }
	};
	part("stats", function()
	{
		local own = b.getBaseProperties(), now = b.getCurrentProperties(), A = ::Const.Attributes, talents = b.getTalents();
		local stat = function( _name, _icon, _key, _index, _now )
		{
			return { name = _name, icon = _icon, key = _key, own = own[_key], now = E.first([_now], own[_key]), stars = _index in talents ? talents[_index] : null, index = _index };
		};
		return [
			stat("Hitpoints", "health", "Hitpoints", A.Hitpoints, function() { return b.getHitpointsMax(); }),
			stat("Fatigue", "fatigue", "Stamina", A.Fatigue, function() { return b.getFatigueMax(); }),
			stat("Resolve", "bravery", "Bravery", A.Bravery, function() { return b.getBravery(); }),
			stat("Initiative", "initiative", "Initiative", A.Initiative, function() { return b.getInitiative(); }),
			stat("Melee Skill", "melee_skill", "MeleeSkill", A.MeleeSkill, function() { return now.getMeleeSkill(); }),
			stat("Ranged Skill", "ranged_skill", "RangedSkill", A.RangedSkill, function() { return now.getRangedSkill(); }),
			stat("Melee Defense", "melee_defense", "MeleeDefense", A.MeleeDefense, function() { return now.getMeleeDefense(); }),
			stat("Ranged Defense", "ranged_defense", "RangedDefense", A.RangedDefense, function() { return now.getRangedDefense(); })
		];
	});
	part("armor", function() { return { head = b.getArmor(::Const.BodyPart.Head), body = b.getArmor(::Const.BodyPart.Body), points = b.getActionPointsMax(), hitpoints = b.getHitpoints() }; });
	part("progress", function()
	{
		return { level = b.getLevel(), levels = ::Const.LevelXP.len(), xp = b.m.XP, levelUps = b.m.LevelUps, perkPoints = b.m.PerkPoints, mood = b.getMoodState(), moodName = E.first([function() { return ::Const.MoodStateName[b.getMoodState()]; }], ""), moodIcon = E.first([function() { return ::Const.MoodStateIcon[b.getMoodState()]; }], ""), wage = b.getBaseProperties().DailyWage, cost = b.getDailyCost() };
	});
	part("slots", function()
	{
		local r = [];
		foreach( n in ["Mainhand", "Offhand", "Body", "Head", "Accessory", "Ammo"] )
		{
			local item = items.getItemAtSlot(S[n]);
			r.push({ slot = S[n], name = n, item = item == null || item == -1 ? null : E.itemInfo(item), blocked = items.hasBlockedSlot(S[n]) });
		}
		return r;
	});
	part("bags", function()
	{
		local r = [];
		for( local i = 0; i < items.getUnlockedBagSlots(); ++i )
		{
			local item = items.getItemAtBagSlot(i);
			r.push(item == null || item == -1 ? null : E.itemInfo(item));
		}
		return r;
	});
	part("skills", function()
	{
		local r = [];
		foreach( s in b.getSkills().m.Skills )
		{
			try
			{
				if (s.isGarbage() || E.first([function() { return s.getItem(); }]) != null) continue;
				local kind = E.kindOf(s);
				if (kind == null || s.getID().find("special.") == 0) continue;
				local info = E.skillInfo(s);
				info.kind <- kind;
				E.addRating(info, s, kind, E.scriptOf(s));
				r.push(info);
			}
			catch( e ) {}
		}
		return r;
	});
	part("perkRows", function() { return E.perkRows(b); });
	part("story", function()
	{
		local bg = b.getBackground();
		return { background = bg.getName(), script = E.scriptOf(bg), icon = bg.getIconColored(), text = bg.m.RawDescription };
	});
	return r;
};

// One part of all scripts in a folder: hundreds at once would let the page wait.
::OpenBreditor.Ops.find <- function( _r )
{
	local E = ::OpenBreditor, r = [], bad = 0;
	if (!("Files" in E)) E.Files <- {};
	if (!(_r.what in E.Files)) E.Files[_r.what] <- ::IO.enumerateFiles("scripts/" + _r.what + "/");
	local files = E.Files[_r.what], i = _r.from;
	for( ; i < files.len() && i < _r.from + 60; ++i )
	{
		try
		{
			local o = ::new(files[i]), info = null;
			if (_r.what == "items")
			{
				info = E.itemInfo(o);
				if (typeof info.icon != "string" || info.name == "" || info.icon == "") continue;
				info.bag <- E.canBag(o, null);
				info.type <- E.first([function() { return o.getItemType(); }], 0);
				if ("condition" in info) delete info.condition;
				foreach( k in ["RegularDamage", "RegularDamageMax", "ConditionMax", "MeleeDefense", "RangedDefense", "StaminaModifier"] ) if (E.field(o, k, 0) != 0) info[k] <- E.field(o, k);
			}
			else
			{
				local kind = E.kindOf(o);
				if (kind == null || kind == "perk") continue;
				info = E.skillInfo(o);
				if (info.id == "" || info.name == "" || info.icon == "" || info.id.find("special.") == 0) continue;
				info.kind <- kind;
				try { o.setContainer(::World.getPlayerRoster().getAll()[0].getSkills()); } catch( e ) {}
				E.addRating(info, o, kind, files[i]);
			}
			info.script <- files[i];
			r.push(info);
		}
		catch( e ) { ++bad; }
	}
	return { found = r, next = i < files.len() ? i : null, count = files.len(), bad = bad };
};

::OpenBreditor.Ops.perks <- function( _r )
{
	local all = {}, r = [], places = ::OpenBreditor.perkPlaces();
	local add = function( p )
	{
		if (p == null || !("ID" in p) || !("Script" in p) || p.ID in all) return;
		all[p.ID] <- 1;
		r.push({ id = p.ID, name = "Name" in p ? "" + p.Name : p.ID, icon = "Icon" in p ? p.Icon : "", grey = "IconDisabled" in p ? "" + p.IconDisabled : "", text = "Tooltip" in p ? "" + p.Tooltip : "", tier = p.ID in places ? places[p.ID].tier : 99, group = p.ID in places ? places[p.ID].group : "" });
	};
	try { foreach( p in ::Const.Perks.LookupMap ) add(p); } catch( e ) {}
	try { foreach( p in ::Const.Perks.PerkDefObjects ) add(p); } catch( e ) {}
	try { foreach( row in ::Const.Perks.Perks ) foreach( p in row ) add(p); } catch( e ) {}
	r.sort(@( a, b ) a.name <=> b.name);
	return r;
};

::OpenBreditor.Ops.tooltip <- function( _r )
{
	local E = ::OpenBreditor, item = null;
	if ("script" in _r && _r.script != null) item = ::new(_r.script);
	else if ("id" in _r && _r.id != null) item = E.itemOf(E.bro(_r.id), _r.item);
	else foreach( i in E.stash().m.Items ) if (i != null && i.getInstanceID() == _r.item) item = i;
	if (item == null) throw "This item is gone.";
	local r = [];
	foreach( t in item.getTooltip() )
	{
		if (typeof t != "table" || !("text" in t) || typeof t.text != "string") continue;
		r.push({ type = "type" in t ? t.type : "text", text = t.text, icon = "icon" in t && typeof t.icon == "string" ? t.icon : "" });
	}
	return r;
};

::OpenBreditor.Ops.setStat <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function() { E.setValue(b.getBaseProperties(), _r.key, _r.value); });
};

::OpenBreditor.Ops.setTalent <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		local t = b.getTalents();
		if (t.len() < ::Const.Attributes.COUNT) t.resize(::Const.Attributes.COUNT, 0);
		t[_r.index] = _r.value;
		E.rollLevelUps(b);
	});
};

// The game rolls the numbers of all level-ups in advance, from the talents.
::OpenBreditor.rollLevelUps <- function( _bro )
{
	local left = ::Math.max(0, ::Const.XP.MaxLevelWithPerkpoints - _bro.getLevel());
	_bro.m.Attributes.clear();
	_bro.fillAttributeLevelUpValues(left + ::Math.max(0, _bro.m.LevelUps));
};

::OpenBreditor.Ops.setProgress <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), v = _r.value;
	return E.edit(b, _r.label, function()
	{
		switch( _r.key )
		{
		case "level":
			v = ::Math.max(1, ::Math.min(::Const.LevelXP.len(), v));
			local more = v - b.m.Level, last = ::Const.XP.MaxLevelWithPerkpoints;
			b.m.LevelUps = ::Math.max(0, b.m.LevelUps + more);
			b.m.PerkPoints = ::Math.max(0, b.m.PerkPoints + ::Math.min(v, last) - ::Math.min(b.m.Level, last));
			b.m.Level = v;
			b.m.XP = ::Const.LevelXP[v - 1];
			E.rollLevelUps(b);
			break;
		case "levelUps":
			b.m.LevelUps = ::Math.max(0, v);
			E.rollLevelUps(b);
			break;
		case "perkPoints": b.m.PerkPoints = ::Math.max(0, v); break;
		case "xp":
			local max = b.m.Level < ::Const.LevelXP.len() ? ::Const.LevelXP[b.m.Level] - 1 : 2147483000;
			b.m.XP = ::Math.max(::Const.LevelXP[b.m.Level - 1], ::Math.min(max, v));
			break;
		case "mood": b.m.Mood = ::Math.max(0, ::Math.min(6, v)) + 0.5; break;
		case "wage": b.getBaseProperties().DailyWage = v; break;
		default: throw "There is no such value.";
		}
	});
};

::OpenBreditor.Ops.setText <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), text = "" + _r.value;
	return E.edit(b, _r.label, function()
	{
		switch( _r.key )
		{
		case "name": if (strip(text) == "") throw "A name is needed."; b.setName(strip(text)); break;
		case "title": b.setTitle(strip(text)); break;
		case "story":
			b.getBackground().m.RawDescription = text;
			try { b.getBackground().buildDescription(true); } catch( e ) { b.getBackground().m.Description = text; }
			break;
		default: throw "There is no such text.";
		}
	});
};

::OpenBreditor.Ops.addSkill <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		local skill = ::new(_r.script), skills = b.getSkills();
		if (E.kindOf(skill) == "background")
		{
			local old = b.getBackground();
			skill.m.IsNew = false;
			skills.removeByID(old.getID());
			try { skills.update(); } catch( e ) {}
			skills.add(skill);
			b.m.Background = skill;
			try { if (skill.m.RawDescription == "" ) skill.m.RawDescription = old.m.RawDescription; skill.buildDescription(true); } catch( e ) {}
		}
		else
		{
			if (skills.hasSkill(skill.getID())) throw "That is there already.";
			skills.add(skill);
		}
		if (!skills.hasSkill(skill.getID())) throw "The game does not accept this here.";
	}, true);
};

::OpenBreditor.Ops.removeSkill <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		b.getSkills().removeByID(_r.skill);
		b.getSkills().update();
		if (b.getSkills().hasSkill(_r.skill)) throw "The game does not let this be removed.";
	});
};

::OpenBreditor.Ops.setPerk <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), def = E.perkDef(_r.perk);
	return E.edit(b, _r.label, function()
	{
		local skills = b.getSkills();
		if (_r.on)
		{
			if (skills.hasSkill(def.ID)) return;
			local there = false;
			foreach( row in E.perkRows(b) ) if (row.find(def.ID) != null) there = true;
			// Mods with a perk tree for each man show only what is in it.
			if (!there) E.first([
				function() { b.getPerkTree().addPerk(def.ID, 1); return true; },
				function() { local n = null; foreach( i, p in ::Const.Perks.PerkDefObjects ) if (p.ID == def.ID) n = i; b.getBackground().addPerk(n, 0); return true; }
			]);
			local perk = ::new(def.Script);
			skills.add(perk);
			b.m.PerkPointsSpent += 1;
			if (!skills.hasSkill(def.ID) && !skills.hasSkill(perk.getID())) throw "The game does not accept this perk here.";
		}
		else
		{
			skills.removeByID(def.ID);
			skills.update();
			if (skills.hasSkill(def.ID)) throw "The game does not let this perk be removed.";
			b.m.PerkPointsSpent = ::Math.max(0, b.m.PerkPointsSpent - 1);
		}
	}, true);
};

::OpenBreditor.Ops.equip <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function() { E.wear(b, E.takeItem(_r), _r.slot); }, true);
};

::OpenBreditor.Ops.unequip <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		local item = E.itemOf(b, _r.item);
		E.takeOff(b, item);
		if (_r.keep) E.toStash(item);
	});
};

::OpenBreditor.Ops.addToStash <- function( _r )
{
	local E = ::OpenBreditor, step = E.step(_r.label);
	try { for( local i = 0; i < _r.count; ++i ) E.toStash(E.tryItem(::new(_r.script))); }
	catch( e ) { E.takeBack(step); throw e; }
	E.push(step);
	return true;
};

::OpenBreditor.Ops.removeFromStash <- function( _r )
{
	local E = ::OpenBreditor, step = E.step(_r.label);
	E.takeItem(_r);
	E.push(step);
	return true;
};

// `id` is null for an item of the stash.
::OpenBreditor.Ops.itemValues <- function( _r )
{
	local E = ::OpenBreditor, item = null;
	if (_r.id != null) item = E.itemOf(E.bro(_r.id), _r.item);
	else foreach( i in E.stash().m.Items ) if (i != null && i.getInstanceID() == _r.item) item = i;
	if (item == null) throw "This item is gone.";
	local before = E.plain(item.m), first = E.record(item).List;
	local r = E.values("item " + E.scriptOf(item), item.m, item, ["MagicNumber", "Variant"]);
	// Trying must leave no trace, whatever a mod's script does.
	if (!E.same(first, E.record(item).List)) foreach( k, v in before ) try { item.m[k] = v; } catch( e ) {}
	return r;
};

::OpenBreditor.Ops.setItemValue <- function( _r )
{
	local E = ::OpenBreditor;
	local change = function( _item )
	{
		E.setValue(_item.m, _r.key, _r.value);
		local now = E.field(_item, "Condition"), most = E.field(_item, "ConditionMax");
		if (now != null && most != null && now > most)
		{
			if (_r.key == "Condition") _item.m.ConditionMax = _item.m.Condition;
			else _item.m.Condition = _item.m.ConditionMax;
		}
		try { _item.updateVariant(); } catch( e ) {}
		if (E.record(_item).Bad.len() != 0) throw "That number does not fit into a save.";
	};
	if (_r.id != null)
	{
		local b = E.bro(_r.id);
		return E.edit(b, _r.label, function() { change(E.itemOf(b, _r.item)); b.getItems().updateAppearance(); }, true);
	}
	foreach( item in E.stash().m.Items )
	{
		if (item == null || item.getInstanceID() != _r.item) continue;
		local step = E.step(_r.label);
		E.Touched.push({ Item = item, Values = E.plain(item.m) });
		try { change(item); E.tryItem(item); }
		catch( e ) { E.takeBack(step); throw e; }
		E.push(step);
		return true;
	}
	throw "This item is gone.";
};

::OpenBreditor.Ops.looks <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), colors = E.names(["HairColors"]), r = [];
	foreach( l in E.Looks )
	{
		try
		{
			if (!b.hasSprite(l.Sprites[0])) continue;
			local look = { key = l.Key, name = l.Name, none = "None" in l, options = [], style = E.brushOf(b, l.Sprites[0]), color = "", colors = [] };
			local names = E.names(l.Lists);
			if ("Color" in l)
			{
				local now = E.styleOf(look.style, l.Key, colors);
				look.style = now.style;
				look.color = now.color;
				if (look.color == "") look.color = E.styleOf(E.brushOf(b, l.Key == "hair" ? "beard" : "hair"), l.Key == "hair" ? "beard" : "hair", colors).color;
				if (look.color == "" && colors.len() != 0) look.color = colors[0];
				foreach( n in names ) if (::doesBrushExist(l.Key + "_" + look.color + "_" + n)) look.options.push(n);
				foreach( c in colors )
				{
					local works = false;
					if (look.style != "") works = ::doesBrushExist(l.Key + "_" + c + "_" + look.style);
					else foreach( n in names ) if (::doesBrushExist(l.Key + "_" + c + "_" + n)) { works = true; break; }
					if (works) look.colors.push(c);
				}
			}
			else if (l.Key == "tattoo")
			{
				look.style = "";
				local head = E.brushOf(b, "tattoo_head"), body = E.brushOf(b, "body");
				foreach( n in names )
				{
					if (!::doesBrushExist(n + "_head") && !::doesBrushExist(n + "_" + body)) continue;
					look.options.push(n);
					if (head == n + "_head" || E.brushOf(b, "tattoo_body") == n + "_" + body) look.style = n;
				}
			}
			else foreach( n in names ) if (::doesBrushExist(n)) look.options.push(n);
			r.push(look);
		}
		catch( e ) { ::logWarning("OpenBreditor, " + l.Name + ": " + e); }
	}
	return r;
};

::OpenBreditor.Ops.setLook <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	local id = E.edit(b, _r.label, function() { E.bare(b, false); E.setLook(b, _r.key, _r.style, _r.color); });
	if (_r.bare) E.bare(b, true);
	return id;
};

::OpenBreditor.Ops.setDye <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	local id = E.edit(b, _r.label, function()
	{
		E.bare(b, false);
		foreach( n in (_r.key == "beard" ? ["beard", "beard_top"] : [_r.key]) ) if (b.hasSprite(n)) b.getSprite(n).Color = ::createColor(_r.value);
	});
	if (_r.bare) E.bare(b, true);
	return id;
};

::OpenBreditor.Ops.bare <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	E.bare(b, _r.on);
	return E.brief(b);
};

// Everything else that the save keeps about him.
::OpenBreditor.Ops.more <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), r = [], before = E.snapshot(b);
	local group = function( _key, _name, _table, _owner, _without )
	{
		try { r.push({ key = _key, name = _name, values = E.values(_key + " " + E.plain(_table).len(), _table, _owner, _without) }); }
		catch( e ) { r.push({ key = _key, name = _name, values = [], problem = "" + e }); }
	};
	group("stats", "Attributes", b.getBaseProperties(), b.getBaseProperties(), []);
	group("bro", "Character", b.m, b, ["Name", "Title", "PlaceInFormation"]);
	group("lifetime", "Life So Far", b.m.LifetimeStats, b, []);
	group("background " + b.getBackground().getID(), "Background", b.getBackground().m, b, ["RawDescription", "Description", "IsSerialized", "IsNew"]);
	// Trying must leave no trace. If a mod's script did something of its own, he is put back as he was.
	if (!E.same(before.List, E.record(b).List))
	{
		try { b = E.build(before, b); }
		catch( e )
		{
			E.Broken = E.stash();
			throw "This one could not be put back as before (" + e + "). Load your save again, and do not save this one.";
		}
	}
	return { id = b.getID(), groups = r };
};

::OpenBreditor.Ops.setMore <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		local t = { stats = b.getBaseProperties(), bro = b.m, lifetime = b.m.LifetimeStats, background = b.getBackground().m }[_r.group];
		E.setValue(t, _r.key, _r.value);
	}, true);
};

::OpenBreditor.Ops.heal <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	return E.edit(b, _r.label, function()
	{
		local gone = [];
		foreach( s in b.getSkills().m.Skills ) if (E.kindOf(s) == "injury") gone.push(s.getID());
		foreach( id in gone ) b.getSkills().removeByID(id);
		b.getSkills().update();
		b.setHitpoints(b.getHitpointsMax());
		foreach( item in b.getItems().getAllItems() ) try { if (item.getCondition() < item.getConditionMax()) item.setCondition(item.getConditionMax()); } catch( e ) {}
		b.getItems().updateAppearance();
	});
};

// A brother as text for the page to keep, and back.
::OpenBreditor.Ops.pack <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id), shot = E.snapshot(b), list = shot.List, kinds = "";
	foreach( v in list ) kinds += { bool = "b", integer = "i", float = "f", string = "s" }[typeof v];
	return { kinds = kinds, list = list, looks = shot.Looks, brief = E.brief(b) };
};

::OpenBreditor.Ops.unpack <- function( _r )
{
	local E = ::OpenBreditor, list = [];
	if (::World.getPlayerRoster().getSize() >= ::World.Assets.getBrothersMax()) throw "The company is full.";
	foreach( i, v in _r.list )
	{
		switch( _r.kinds[i] )
		{
		case 'b': list.push(v ? true : false); break;
		case 'i': list.push(v.tointeger()); break;
		case 'f': list.push(v.tofloat()); break;
		default: list.push("" + v);
		}
	}
	return E.join({ List = list, Looks = _r.looks });
};

::OpenBreditor.Ops.copy <- function( _r )
{
	if (::World.getPlayerRoster().getSize() >= ::World.Assets.getBrothersMax()) throw "The company is full.";
	return ::OpenBreditor.join(::OpenBreditor.snapshot(::OpenBreditor.bro(_r.id)));
};

::OpenBreditor.join <- function( _shot )
{
	local taken = {}, place = 0;
	foreach( o in ::World.getPlayerRoster().getAll() ) taken[o.getPlaceInFormation()] <- 1;
	while( place in taken ) ++place;
	local b = this.build(_shot);
	b.getFlags().remove("IsPlayerCharacter"); // the campaign ends with the one who began it, not with his copy
	b.setPlaceInFormation(place);
	return b.getID();
};

::OpenBreditor.Ops.dismiss <- function( _r )
{
	local E = ::OpenBreditor, b = E.bro(_r.id);
	if (::World.getPlayerRoster().getSize() < 2) throw "The company needs at least one.";
	if (E.first([function() { return b.getFlags().get("IsPlayerCharacter"); }], false)) throw "The campaign would end without this one.";
	local step = E.step("", b);
	try { foreach( item in b.getItems().getAllItems() ) { E.takeOff(b, item); E.toStash(item); } }
	catch( e )
	{
		local text = "" + e;
		throw { Text = text + " Nothing was changed.", ID = E.takeBack(step) };
	}
	::World.getPlayerRoster().remove(b);
	E.Undo.clear();
	E.mark();
	return true;
};

::OpenBreditor.Ops.undo <- function( _r )
{
	local E = ::OpenBreditor;
	E.usable();
	if (E.Undo.len() == 0) throw "There is nothing to undo.";
	local id = E.takeBack(E.Undo.top());
	E.Undo.pop();
	return id;
};

::OpenBreditor.Assets <- [
	["Crowns", "asset_money", "Money"], ["Tools and supplies", "asset_supplies", "ArmorParts"], ["Medicine", "asset_medicine", "Medicine"],
	["Ammunition", "asset_ammo", "Ammo"], ["Renown", "asset_business_reputation", "BusinessReputation"], ["Reputation", "asset_moral_reputation", "MoralReputation"]
];

::OpenBreditor.Ops.company <- function( _r )
{
	local r = [], a = ::World.Assets;
	foreach( n in ::OpenBreditor.Assets ) { try { r.push({ name = n[0], icon = n[1], key = n[2], value = a["get" + n[2]]().tointeger() }); } catch( e ) {} }
	return r;
};

::OpenBreditor.Ops.setCompany <- function( _r )
{
	// More would not fit into the game's numbers.
	local a = ::World.Assets, v = _r.value > 2000000000 ? 2000000000 : ::Math.max(0, _r.value.tointeger()), known = false;
	foreach( n in ::OpenBreditor.Assets ) if (n[2] == _r.key) known = true;
	if (!known) throw "There is no such value.";
	a["add" + _r.key](v - a["get" + _r.key]());
	return a["get" + _r.key]().tointeger();
};

// Edits of last time are not to be undone any more: who knows what happened since.
::OpenBreditor.Ops.open <- function( _r )
{
	local E = ::OpenBreditor;
	E.Undo.clear();
	E.Trusted = {};
	E.mark();
	return true;
};

::OpenBreditor.Ops.close <- function( _r )
{
	::OpenBreditor.Undo.clear();
	::OpenBreditor.show();
	return true;
};

// Lets the game show what was changed.
::OpenBreditor.show <- function()
{
	foreach( b in ::World.getPlayerRoster().getAll() ) try { b.getItems().updateAppearance(); b.setDirty(true); } catch( e ) {}
	try { ::World.State.get().updateTopbarAssets(); } catch( e ) {}
};

// The names of all saves with their companies, so that none is replaced by mistake.
::OpenBreditor.Ops.saves <- function( _r )
{
	local r = [];
	foreach( m in ::PersistenceManager.queryStorages() )
	{
		local company = "";
		try { company = m.getString("groupname"); } catch( e ) {}
		r.push({ file = m.getFileName(), company = company });
	}
	return r;
};

// All that a page shows, in one answer.
::OpenBreditor.Ops.all <- function( _r )
{
	local O = ::OpenBreditor.Ops, state = O.state(_r), id = "id" in _r ? _r.id : null;
	local there = false;
	foreach( b in state.bros ) if (b.id == id) there = true;
	if (!there) id = state.bros[0].id;
	return { state = state, bro = O.bro({ id = id }), stash = O.stash(_r) };
};

::OpenBreditor.Ops.save <- function( _r )
{
	local E = ::OpenBreditor;
	E.usable();
	E.show();
	// Everything is written once to nowhere first: what a mod cannot write must not end up as half a save.
	foreach( b in ::World.getPlayerRoster().getAll() ) E.record(b);
	foreach( item in E.stash().m.Items )
	{
		if (item != null) { try { E.record(item); } catch( e ) { throw item.getName() + ": " + e; } }
	}
	::World.State.get().saveCampaign(_r.file, _r.file);
	return true;
};

::OpenBreditor.Object.request <- function( _r )
{
	local E = ::OpenBreditor;
	try
	{
		if (!(_r.op in E.Ops)) throw "OpenBros and its script do not fit together: update OpenBros.";
		if (!("State" in ::World) || ::World.State == null || ::World.State.get() == null || ::World.getPlayerRoster().getSize() == 0) throw "Load a campaign first.";
		if (::Tactical.isActive()) throw "OpenBreditor cannot be used in a battle.";
		return { ok = true, data = E.Ops[_r.op](_r) };
	}
	catch( e )
	{
		local r = typeof e == "table" && "Text" in e ? { ok = false, error = e.Text, id = e.ID } : { ok = false, error = "" + e };
		::logWarning("OpenBreditor, " + _r.op + ": " + r.error);
		return r;
	}
};

// The page has its side registered before it lets the game connect its own screens. Ours goes with the first of them.
if ("UI" in ::getroottable())
{
	local connect = ::UI.connect;
	::UI.connect = function( _name, _object )
	{
		local handle = connect.call(::UI, _name, _object);
		if (::OpenBreditor.Handle == null)
		{
			try { ::OpenBreditor.Handle = connect.call(::UI, "OpenBreditor", ::OpenBreditor.Object); }
			catch( e ) { ::logWarning("OpenBreditor is not connected: " + e); }
		}
		return handle;
	};
}
