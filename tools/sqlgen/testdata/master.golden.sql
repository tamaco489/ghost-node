-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。

INSERT INTO items (id, name, category, rarity, max_stack, stamina_recovery) VALUES
  (1, '鉄の剣', 'weapon', 1, 1, NULL),
  (2, '旅人''s 盾', 'armor', 5, 1, NULL),
  (10, '木片 \ :name', 'material', 1, 200, NULL),
  (11, '粘土
(2 行目)', 'material', 1, 99, NULL),
  (20, '水薬', 'consumable', 1, 99, 1);

INSERT INTO quests (id, name, stamina_cost) VALUES
  (1, 'はじまりの森', 1);

INSERT INTO quest_drops (quest_id, item_id, probability, min_quantity, max_quantity) VALUES
  (1, 10, 10000, 1, 3),
  (1, 11, 0, 1, 1);

INSERT INTO recipes (id, output_item_id, coins_cost, success_rate) VALUES
  (1, 1, 0, 0),
  (2, 2, 100, 10000);

INSERT INTO recipe_materials (recipe_id, item_id, quantity) VALUES
  (1, 10, 10),
  (2, 10, 3),
  (2, 11, 1);

INSERT INTO gachas (id, starts_at, ends_at, price_single, price_ten) VALUES
  (1, '2000-01-01T00:00:00Z', '2099-12-31T23:59:59.123456Z', 0, 0),
  (2, '2000-01-01T00:00:00Z', '2000-12-31T23:59:59Z', 300, 3000);

INSERT INTO gacha_items (gacha_id, item_id, probability) VALUES
  (1, 1, 4000),
  (1, 2, 6000),
  (2, 1, 10000);

INSERT INTO login_bonus_rewards (day, reward_type, item_id, quantity) VALUES
  (1, 'coins', NULL, 1),
  (2, 'item', 20, 1),
  (3, 'free_gems', NULL, 100),
  (4, 'free_gems', NULL, 150),
  (5, 'free_gems', NULL, 200),
  (6, 'free_gems', NULL, 250),
  (7, 'free_gems', NULL, 300);

INSERT INTO products (id, paid_gems) VALUES
  ('gems_10', 1),
  ('gems_2', 2);

INSERT INTO limited_items (id, item_id, price_paid_gems, stock_total, sale_starts_at, sale_ends_at) VALUES
  (1, 1, 0, 0, '2000-01-01T00:00:00Z', '2099-12-31T23:59:59Z');

INSERT INTO notices (id, title, body, published_at) VALUES
  (1, '"引用", カンマ', ':''loaded_at''); -- ''', '2026-01-01T00:00:00Z');

INSERT INTO events (id, name, type, starts_at, ends_at) VALUES
  (1, 'スコアアタック', 'ranking', '2000-01-01T00:00:00Z', '2099-12-31T23:59:59Z'),
  (2, '影の襲来', 'raid', '2000-01-01T00:00:00Z', '2099-12-31T23:59:59Z'),
  (3, '販売会', 'limited_sale', '2000-01-01T00:00:00Z', '2099-12-31T23:59:59Z');

INSERT INTO master_meta (version, loaded_at) VALUES ('f7aad63f9a4c', :'loaded_at');
