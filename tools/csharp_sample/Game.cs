// The made-up game of MMOD's tests (see tools/fake_mono), as C#.

namespace Game
{
    public enum Difficulty
    {
        Easy,
        Normal,
        Hard
    }

    public class Inventory
    {
        public int coins = 42;
        public int items = 3;
    }

    public class PlayerStats
    {
        public static int count;

        private float health = 100f;
        public int gold = 250;
        private double speed = 1.5;
        public string name = "Gnome";
        public Inventory inventory = new Inventory();
        public bool alive = true;

        public float Health => health;

        public void TakeDamage(float amount)
        {
            health -= amount;
            if (health <= 0f)
            {
                health = 0f;
                alive = false;
            }
        }
    }

    public class GameManager
    {
        public const int MaxPlayers = 4;
        public static GameManager instance;
        public static Difficulty difficulty = Difficulty.Hard;

        public PlayerStats player = new PlayerStats();
        public int level = 3;

        public class Settings
        {
            public float volume = 0.8f;
        }

        public void Update()
        {
            player.TakeDamage(0f);
        }
    }
}
