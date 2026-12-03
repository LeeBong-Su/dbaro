-- 스키마 비교 테스트용 두 데이터베이스 (MySQL·MariaDB, root로 실행한다). 엔진 테스트(RealDbTest)가 시작할 때 다시 만든다.
-- dbaro_cmp_src(원본)와 dbaro_cmp_dst(대상)는 일부러 다르다:
--   같음: dept, dept_v / 다름: emp(컬럼·키·인덱스·코멘트), emp_v, emp_count
--   원본에만: bonus, raise_sal, emp_trg / 대상에만: legacy, old_v, old_fn
DROP DATABASE IF EXISTS dbaro_cmp_src;
DROP DATABASE IF EXISTS dbaro_cmp_dst;
CREATE DATABASE dbaro_cmp_src;
CREATE DATABASE dbaro_cmp_dst;

-- 원본 ------------------------------------------------------------------

CREATE TABLE dbaro_cmp_src.dept (
  id   int NOT NULL PRIMARY KEY,
  name varchar(40) NOT NULL
) COMMENT '부서';

CREATE TABLE dbaro_cmp_src.emp (
  id      int NOT NULL AUTO_INCREMENT PRIMARY KEY,
  dept_id int,
  ename   varchar(40) NOT NULL COMMENT '이름',
  email   varchar(100),
  sal     decimal(9,2) DEFAULT 1000 CHECK (sal >= 0),
  updated datetime,
  FOREIGN KEY (dept_id) REFERENCES dbaro_cmp_src.dept (id)
);
ALTER TABLE dbaro_cmp_src.emp ADD CONSTRAINT emp_email_uk UNIQUE (email);
CREATE INDEX emp_ename_ix ON dbaro_cmp_src.emp (ename, dept_id);

CREATE TABLE dbaro_cmp_src.bonus (
  id     bigint NOT NULL AUTO_INCREMENT PRIMARY KEY,
  emp_id int NOT NULL,
  amount decimal(9,2),
  CONSTRAINT bonus_emp_fk FOREIGN KEY (emp_id) REFERENCES dbaro_cmp_src.emp (id)
) COMMENT '상여';

CREATE VIEW dbaro_cmp_src.emp_v AS SELECT id, ename, email FROM dbaro_cmp_src.emp;
CREATE VIEW dbaro_cmp_src.dept_v AS SELECT id, name FROM dbaro_cmp_src.dept;

DELIMITER $$
CREATE FUNCTION dbaro_cmp_src.emp_count(p_dept int) RETURNS int READS SQL DATA
BEGIN
  RETURN (SELECT COUNT(*) FROM dbaro_cmp_src.emp WHERE dept_id = p_dept);
END$$
CREATE PROCEDURE dbaro_cmp_src.raise_sal(p_pct int)
BEGIN
  UPDATE dbaro_cmp_src.emp SET sal = sal * (1 + p_pct / 100);
END$$
CREATE TRIGGER dbaro_cmp_src.emp_trg BEFORE UPDATE ON dbaro_cmp_src.emp FOR EACH ROW SET NEW.updated = NOW()$$
DELIMITER ;

-- 대상 ------------------------------------------------------------------

CREATE TABLE dbaro_cmp_dst.dept (
  id   int NOT NULL PRIMARY KEY,
  name varchar(40) NOT NULL
) COMMENT '부서';

CREATE TABLE dbaro_cmp_dst.emp (
  id       int NOT NULL AUTO_INCREMENT PRIMARY KEY,
  dept_id  int,
  ename    varchar(20) NOT NULL COMMENT '사원 이름',
  sal      decimal(9,2) DEFAULT 500 CHECK (sal>=0),
  updated  datetime,
  old_flag char(1),
  FOREIGN KEY (dept_id) REFERENCES dbaro_cmp_dst.dept (id)
);
CREATE INDEX emp_ename_ix ON dbaro_cmp_dst.emp (ename);

CREATE TABLE dbaro_cmp_dst.legacy (id int NOT NULL PRIMARY KEY);

CREATE VIEW dbaro_cmp_dst.emp_v AS SELECT id, ename FROM dbaro_cmp_dst.emp;
CREATE VIEW dbaro_cmp_dst.dept_v AS SELECT id, name FROM dbaro_cmp_dst.dept;
CREATE VIEW dbaro_cmp_dst.old_v AS SELECT id FROM dbaro_cmp_dst.legacy;

DELIMITER $$
CREATE FUNCTION dbaro_cmp_dst.emp_count(p_dept int) RETURNS int READS SQL DATA
BEGIN
  RETURN (SELECT COUNT(*) FROM dbaro_cmp_dst.emp);
END$$
CREATE FUNCTION dbaro_cmp_dst.old_fn() RETURNS int DETERMINISTIC
BEGIN
  RETURN 1;
END$$
DELIMITER ;
