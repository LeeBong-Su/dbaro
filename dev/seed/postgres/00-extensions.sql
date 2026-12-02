-- Top SQL 모니터가 읽는 문장 통계 (서버는 docker-compose.yml에서 shared_preload_libraries로 올린다)
CREATE EXTENSION IF NOT EXISTS pg_stat_statements;
