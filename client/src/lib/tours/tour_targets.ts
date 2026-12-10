import type { TourTarget } from '../../../SimpleGame/ui/src/lib/tour/tour-types';

/** Resolves a live SimpleGame target, or null when it is unavailable. */
export type tour_target_resolver = () => TourTarget | null;

/** Resolves a composite target instance, or null when it is unavailable. */
export type tour_target_family_resolver = (instance: string) => TourTarget | null;

/** Parsed semantic target ID. */
export type parsed_tour_target_id = {
  family: string;
  instance: string | null;
};

/** Registry of engine-owned tour target IDs for one active game instance. */
export interface tour_target_registry {
  register(id: string, resolver: tour_target_resolver): void;
  register_family(family: string, resolver: tour_target_family_resolver): void;
  resolve(id: string): TourTarget | null;
  has(id: string): boolean;
  list_ids(): string[];
  clear(): void;
}

const ID_PATTERN: RegExp = /^[a-z0-9_]+\.[a-z0-9_]+(?::[a-z0-9_]+)?$/;
const FAMILY_PATTERN: RegExp = /^[a-z0-9_]+\.[a-z0-9_]+$/;

/**
 * Parses a semantic target ID into its family and optional instance.
 *
 * @param id - Target ID such as `td.wave_button` or `td.unit:swordsman`
 * @returns Parsed family/instance, or null for invalid syntax
 */
export function parse_tour_target_id(id: string): parsed_tour_target_id | null {
  if (!ID_PATTERN.test(id)) return null;
  const colon = id.indexOf(':');
  if (colon < 0) return { family: id, instance: null };
  return { family: id.slice(0, colon), instance: id.slice(colon + 1) };
}

/**
 * Creates an empty, per-game target registry.
 *
 * Registration happens when the game engine creates a target. The registry is
 * cleared on game teardown so closures never outlive their live objects.
 *
 * @returns A new target registry
 */
export function create_tour_target_registry(): tour_target_registry {
  const exact = new Map<string, tour_target_resolver>();
  const families = new Map<string, tour_target_family_resolver>();

  return {
    register(id: string, resolver: tour_target_resolver): void {
      if (!ID_PATTERN.test(id) || id.includes(':')) {
        throw new Error(`Invalid static tour target ID: ${id}`);
      }
      exact.set(id, resolver);
    },

    register_family(family: string, resolver: tour_target_family_resolver): void {
      if (!FAMILY_PATTERN.test(family)) {
        throw new Error(`Invalid tour target family: ${family}`);
      }
      families.set(family, resolver);
    },

    resolve(id: string): TourTarget | null {
      const direct = exact.get(id);
      if (direct) return direct();
      const parsed = parse_tour_target_id(id);
      if (!parsed || parsed.instance === null) return null;
      const family = families.get(parsed.family);
      return family ? family(parsed.instance) : null;
    },

    has(id: string): boolean {
      if (exact.has(id)) return true;
      const parsed = parse_tour_target_id(id);
      return parsed !== null && parsed.instance !== null && families.has(parsed.family);
    },

    list_ids(): string[] {
      return [
        ...exact.keys(),
        ...[...families.keys()].map(family => `${family}:*`)
      ].sort();
    },

    clear(): void {
      exact.clear();
      families.clear();
    }
  };
}
