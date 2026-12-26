/**
 * Enhanced crafter 1.5.0 heartbeat / request bridge (protocol v150).
 *
 * This file is intentionally free of Minecraft imports so the handshake can
 * be tested deterministically. The runtime passes live scoreboard and player
 * accessors; this module never writes inventory items directly.
 */

export const BRIDGE_HEARTBEAT_OBJECTIVE = "mfbctl_hb";
export const BRIDGE_CONFIRM_OBJECTIVE = "mfbctl_bp";
export const BRIDGE_REQUEST_OBJECTIVE = "mfbctl_req";
export const BRIDGE_HEARTBEAT_INTERVAL_TICKS = 20;
export const BRIDGE_TIMEOUT_TICKS = 45;
export const TECHNICAL_LOCK_ITEM = "mineblyat:ec_lock";
export const TECHNICAL_UNLOCK_ITEM = "mineblyat:ec_unlock";
export const TECHNICAL_SLOT = 18;

export function isTechnicalItemId(typeId: unknown): boolean {
  return typeId === TECHNICAL_LOCK_ITEM || typeId === TECHNICAL_UNLOCK_ITEM;
}

export interface BridgePlayer {
  id: string;
  name: string;
  isValid?: boolean;
}

export interface BridgeObjective {
  getScore(participant: unknown): number | undefined;
  setScore(participant: unknown, score: number): void;
}

export interface BridgeOptions<P extends BridgePlayer = BridgePlayer, O extends BridgeObjective = BridgeObjective> {
  now: () => number;
  getPlayers: () => readonly P[];
  getObjective: (objectiveId: string) => O | undefined;
  addObjective?: (objectiveId: string, displayName?: string) => O;
  onModeChange?: (player: P, native: boolean) => void;
  onRequest: (player: P) => void;
}

interface PlayerState<P extends BridgePlayer> {
  player: P;
  heartbeatInitialized: boolean;
  lastHeartbeat: number | undefined;
  acceptedAtTick: number;
  native: boolean;
  requestInitialized: boolean;
  lastRequest: number;
}

function validHeartbeat(value: unknown): value is number {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= 1 && value <= 2_147_483_647;
}

function validRequest(value: unknown): value is number {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= 0 && value <= 2_147_483_647;
}

function readScore(objective: BridgeObjective | undefined, player: BridgePlayer): { participant: unknown; value: number } | undefined {
  if (!objective) return undefined;
  for (const participant of [player, player.name]) {
    try {
      const value = objective.getScore(participant);
      if (typeof value === "number" && Number.isFinite(value)) return { participant, value };
    } catch {
      // A participant without a score is normal; try the display-name key.
    }
  }
  return undefined;
}

/**
 * Per-player handshake state. A scoreboard value is acknowledged only after
 * it changes from the value observed when this player/process was first seen.
 * That makes a restart (or a late-joining player) adopt the old score as a
 * baseline rather than replaying it as a fresh request.
 */
export class CrafterBridge<P extends BridgePlayer = BridgePlayer, O extends BridgeObjective = BridgeObjective> {
  private readonly states = new Map<string, PlayerState<P>>();
  private readonly options: BridgeOptions<P, O>;

  constructor(options: BridgeOptions<P, O>) {
    this.options = options;
  }

  isNativeActive(playerId: string): boolean {
    return this.states.get(playerId)?.native === true;
  }

  /** Number of players whose heartbeat is currently confirmed. */
  get activePlayerCount(): number {
    let count = 0;
    for (const state of this.states.values()) if (state.native) count += 1;
    return count;
  }

  isObservedHeartbeat(playerId: string): boolean {
    return this.states.get(playerId)?.heartbeatInitialized === true;
  }

  tick(now: number = this.options.now()): void {
    let players: readonly P[];
    try {
      players = this.options.getPlayers();
    } catch {
      return;
    }
    const online = new Map<string, P>();
    for (const player of players) {
      if (!player || typeof player.id !== "string" || typeof player.name !== "string") continue;
      if (player.isValid === false) continue;
      online.set(player.id, player);
    }
    for (const [id, state] of this.states) {
      if (online.has(id)) continue;
      this.deactivate(state);
      this.states.delete(id);
    }
    for (const player of online.values()) {
      let state = this.states.get(player.id);
      if (!state) {
        state = {
          player,
          heartbeatInitialized: false,
          lastHeartbeat: undefined,
          acceptedAtTick: now,
          native: false,
          requestInitialized: false,
          lastRequest: 0,
        };
        this.states.set(player.id, state);
      } else {
        state.player = player;
      }
      this.tickPlayer(state, now);
    }
  }

  private deactivate(state: PlayerState<P>): void {
    if (!state.native) return;
    state.native = false;
    try {
      this.options.onModeChange?.(state.player, false);
    } catch {
      // Runtime cleanup must not break the bridge for other players.
    }
  }

  private tickPlayer(state: PlayerState<P>, now: number): void {
    const player = state.player;
    const heartbeat = readScore(this.options.getObjective(BRIDGE_HEARTBEAT_OBJECTIVE), player);
    const hb = heartbeat && validHeartbeat(heartbeat.value) ? heartbeat.value : undefined;

    if (!state.heartbeatInitialized) {
      // First observation is only a baseline, never a confirmation.
      state.heartbeatInitialized = true;
      state.lastHeartbeat = hb;
    } else if (hb !== undefined && hb !== state.lastHeartbeat) {
      // A changed, valid heartbeat is the only event that may be confirmed.
      let confirmed = false;
      try {
        let objective = this.options.getObjective(BRIDGE_CONFIRM_OBJECTIVE);
        if (!objective && this.options.addObjective) {
          objective = this.options.addObjective(BRIDGE_CONFIRM_OBJECTIVE);
        }
        if (objective) {
          objective.setScore(heartbeat!.participant, hb);
          confirmed = true;
        }
      } catch {
        confirmed = false;
      }
      if (confirmed) {
        state.lastHeartbeat = hb;
        state.acceptedAtTick = now;
        if (!state.native) {
          state.native = true;
          try {
            this.options.onModeChange?.(player, true);
          } catch {
            // The state remains native; subsequent ticks still enforce safety.
          }
        }
      }
    }

    if (state.native && now - state.acceptedAtTick > BRIDGE_TIMEOUT_TICKS) {
      this.deactivate(state);
    }

    // Request changes are always consumed, even while inactive or without an
    // open container, so a later open can never replay an old click.
    const request = readScore(this.options.getObjective(BRIDGE_REQUEST_OBJECTIVE), player);
    const req = request && validRequest(request.value) ? request.value : 0;
    if (!state.requestInitialized) {
      state.requestInitialized = true;
      state.lastRequest = req;
      return;
    }
    if (req === state.lastRequest) return;
    const advanced = req > state.lastRequest;
    state.lastRequest = req;
    if (!advanced || !state.native) return;
    try {
      this.options.onRequest(player);
    } catch {
      // A runtime failure must not stop heartbeat/request handling for others.
    }
  }
}
