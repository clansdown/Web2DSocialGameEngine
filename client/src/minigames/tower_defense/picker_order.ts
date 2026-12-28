/**
 * Pure ordering helper for Tower Defense picker columns.
 *
 * Introduction (unlock) order comes from the server's `piece_order`, which is
 * derived from `unit_unlocks.json`. Any piece the server did not list keeps its
 * original catalog order after the ordered ones, so a missing or older payload
 * still renders every piece.
 */

/**
 * Orders available picker pieces by introduction order.
 *
 * @param catalog_ids - Piece ids present in the received catalogs.
 * @param piece_order - Server-provided introduction order, oldest first.
 * @returns Piece ids in picker display order (top = oldest, bottom = newest).
 */
export function order_picker_piece_ids(
  catalog_ids: readonly string[],
  piece_order: readonly string[] | undefined
): string[] {
  const available = new Set<string>(catalog_ids);
  const ordered: string[] = [];
  const seen = new Set<string>();
  for (const id of piece_order ?? []) {
    if (!available.has(id) || seen.has(id)) continue;
    seen.add(id);
    ordered.push(id);
  }
  for (const id of catalog_ids) {
    if (seen.has(id)) continue;
    seen.add(id);
    ordered.push(id);
  }
  return ordered;
}
